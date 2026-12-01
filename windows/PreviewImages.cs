using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;
using System.Text.RegularExpressions;

// One cache per disposable selection host. Live requests own leases. A small
// disk-only LRU keeps processed still images available when switching back.
internal sealed class PreviewImages : IDisposable
{
    internal const int ByteLimit = 12 * 1024 * 1024;
    internal static readonly Regex NamePattern = new Regex(@"\Aimage-[0-9a-f]{64}\.(jpg|png)\z");
    private byte[] key;
    private readonly Dictionary<string, Asset> assets = new Dictionary<string, Asset>();
    private readonly Dictionary<Key, LinkedListNode<Derivative>> derivatives =
        new Dictionary<Key, LinkedListNode<Derivative>>();
    private readonly LinkedList<Derivative> recent = new LinkedList<Derivative>();
    private readonly bool keepDerivatives;
    private int cachedBytes;

    internal PreviewImages(bool keepDerivatives = true)
    {
        this.keepDerivatives = keepDerivatives;
    }

    // The per-host secret is needed only when staging the first image, not
    // when prewarming the shell host or opening text. Never use an unkeyed hash.
    private byte[] Secret()
    {
        if (key != null) return key;
        var fresh = new byte[32];
        using (var random = RandomNumberGenerator.Create()) random.GetBytes(fresh);
        return key = fresh;
    }

    private sealed class Asset
    {
        internal string Path;
        internal FileStream Pin;
        internal int References, Bytes;
    }

    internal struct Key : IEquatable<Key>
    {
        private readonly uint volume;
        private readonly ulong index, size, writeTime;
        private readonly string mode;

        internal Key(PreviewEdit.Version file, string mode)
        {
            volume = file.Volume;
            index = ((ulong)file.IndexHigh << 32) | file.IndexLow;
            size = ((ulong)file.SizeHigh << 32) | file.SizeLow;
            writeTime = ((ulong)file.WriteHigh << 32) | file.WriteLow;
            this.mode = mode;
        }

        public bool Equals(Key other)
        {
            return volume == other.volume && index == other.index && size == other.size &&
                writeTime == other.writeTime && mode == other.mode;
        }

        public override bool Equals(object other) { return other is Key && Equals((Key)other); }

        public override int GetHashCode()
        {
            unchecked { return (((int)volume * 397 ^ index.GetHashCode()) * 397 ^ size.GetHashCode()) *
                397 ^ writeTime.GetHashCode() ^ (mode == null ? 0 : mode.GetHashCode()); }
        }
    }

    private sealed class Derivative
    {
        internal Key Key;
        internal Lease Image;
        internal int Width, Height, ImageWidth, ImageHeight, PageCount;
        internal bool StillOnly;
    }

    internal sealed class Lease : IDisposable
    {
        internal readonly string Name;
        internal readonly int Bytes;
        private Action release;
        internal Lease(string name, int bytes, Action release)
        { Name = name; Bytes = bytes; this.release = release; }
        public void Dispose()
        {
            if (release == null) return;
            release();
            release = null;
        }
    }

    private string Digest(Stream stream)
    {
        using (var hash = new HMACSHA256(Secret())) return Hex(hash.ComputeHash(stream));
    }

    private static string Hex(byte[] bytes) { return BitConverter.ToString(bytes).Replace("-", "").ToLowerInvariant(); }

    internal Lease Stage(string root, string kind, byte[] bytes, string temp)
    {
        string digest;
        int length;
        if (temp == null)
        {
            using (var hash = new HMACSHA256(Secret())) digest = Hex(hash.ComputeHash(bytes));
            length = bytes.Length;
        }
        else
        {
            using (var stream = File.OpenRead(temp))
            {
                length = checked((int)stream.Length);
                digest = Digest(stream);
            }
        }

        string name = "image-" + digest + "." + kind, path = Path.Combine(root, name);
        Asset asset;
        if (!assets.TryGetValue(path, out asset))
        {
            if (temp != null) File.Move(temp, path);
            else using (var stream = new FileStream(path, FileMode.CreateNew, FileAccess.Write, FileShare.None))
                stream.Write(bytes, 0, bytes.Length);
            // Keep all request and LRU references readable, but deny cross-process
            // deletion until the last reference is gone or the host exits.
            var pin = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite, 1);
            assets.Add(path, asset = new Asset { Path = path, Bytes = length, Pin = pin });
        }
        else if (temp != null) File.Delete(temp);
        return Retain(asset);
    }

    private Lease Retain(Asset asset)
    {
        asset.References++;
        return new Lease(Path.GetFileName(asset.Path), asset.Bytes, () => {
            if (--asset.References != 0) return;
            assets.Remove(asset.Path);
            asset.Pin.Dispose();
            try { PreviewRequest.RetryTransientCleanup(() => File.Delete(asset.Path)); }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        });
    }

    internal Lease Find(string root, Key key, Dictionary<string, object> data)
    {
        LinkedListNode<Derivative> entry;
        if (!derivatives.TryGetValue(key, out entry)) return null;
        var cached = entry.Value;
        string path = Path.Combine(root, cached.Image.Name);
        if (!File.Exists(path) || (File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0)
        { Remove(entry); return null; }
        recent.Remove(entry);
        recent.AddFirst(entry);
        data["width"] = cached.Width; data["height"] = cached.Height;
        data["imageWidth"] = cached.ImageWidth; data["imageHeight"] = cached.ImageHeight;
        if (cached.StillOnly) data["stillOnly"] = true;
        if (cached.PageCount > 0) data["pageCount"] = cached.PageCount;
        return Retain(assets[path]);
    }

    internal void Remember(string root, Key key, Lease image, Dictionary<string, object> data)
    {
        if (!keepDerivatives) return;
        LinkedListNode<Derivative> older;
        if (derivatives.TryGetValue(key, out older)) Remove(older);
        object pages;
        var derivative = new Derivative {
            Key = key, Image = Retain(assets[Path.Combine(root, image.Name)]),
            Width = (int)data["width"], Height = (int)data["height"],
            ImageWidth = (int)data["imageWidth"], ImageHeight = (int)data["imageHeight"],
            StillOnly = data.ContainsKey("stillOnly"),
            PageCount = data.TryGetValue("pageCount", out pages) ? (int)pages : 0
        };
        derivatives.Add(key, recent.AddFirst(derivative));
        cachedBytes += image.Bytes;
        while (recent.Count > 8 || cachedBytes > 32 * 1024 * 1024) Remove(recent.Last);
    }

    private void Remove(LinkedListNode<Derivative> entry)
    {
        recent.Remove(entry);
        derivatives.Remove(entry.Value.Key);
        cachedBytes -= entry.Value.Image.Bytes;
        entry.Value.Image.Dispose();
    }

    internal void ClearIdleCache() { while (recent.Last != null) Remove(recent.Last); }

    public void Dispose()
    {
        ClearIdleCache();
        if (key != null) Array.Clear(key, 0, key.Length);
    }
}
