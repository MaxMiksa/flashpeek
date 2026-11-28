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
    private readonly byte[] key = new byte[32];
    private readonly Dictionary<string, Asset> assets = new Dictionary<string, Asset>();
    private readonly Dictionary<string, LinkedListNode<Derivative>> derivatives =
        new Dictionary<string, LinkedListNode<Derivative>>();
    private readonly LinkedList<Derivative> recent = new LinkedList<Derivative>();
    private readonly bool keepDerivatives;
    private int cachedBytes;

    internal PreviewImages(bool keepDerivatives = true)
    {
        this.keepDerivatives = keepDerivatives;
        using (var random = RandomNumberGenerator.Create()) random.GetBytes(key);
    }

    private sealed class Asset
    {
        internal string Path;
        internal int References, Bytes;
    }

    private sealed class Derivative
    {
        internal string Key;
        internal Lease Image;
        internal int Width, Height, ImageWidth, ImageHeight, PageCount;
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

    internal string Digest(Stream stream)
    {
        using (var hash = new HMACSHA256(key)) return Hex(hash.ComputeHash(stream));
    }

    private static string Hex(byte[] bytes) { return BitConverter.ToString(bytes).Replace("-", "").ToLowerInvariant(); }

    internal Lease Stage(string root, string kind, byte[] bytes, string temp)
    {
        string digest;
        int length;
        if (temp == null)
        {
            using (var hash = new HMACSHA256(key)) digest = Hex(hash.ComputeHash(bytes));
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
            assets.Add(path, asset = new Asset { Path = path, Bytes = length });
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
            try { File.Delete(asset.Path); }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        });
    }

    internal Lease Find(string root, string key, Dictionary<string, object> data)
    {
        LinkedListNode<Derivative> entry;
        if (key == null || !derivatives.TryGetValue(key, out entry)) return null;
        var cached = entry.Value;
        string path = Path.Combine(root, cached.Image.Name);
        if (!File.Exists(path) || (File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0)
        { Remove(entry); return null; }
        recent.Remove(entry);
        recent.AddFirst(entry);
        data["width"] = cached.Width; data["height"] = cached.Height;
        data["imageWidth"] = cached.ImageWidth; data["imageHeight"] = cached.ImageHeight;
        if (cached.PageCount > 0) data["pageCount"] = cached.PageCount;
        return Retain(assets[path]);
    }

    internal void Remember(string root, string key, Lease image, Dictionary<string, object> data)
    {
        if (!keepDerivatives || key == null) return;
        LinkedListNode<Derivative> older;
        if (derivatives.TryGetValue(key, out older)) Remove(older);
        object pages;
        var derivative = new Derivative {
            Key = key, Image = Retain(assets[Path.Combine(root, image.Name)]),
            Width = (int)data["width"], Height = (int)data["height"],
            ImageWidth = (int)data["imageWidth"], ImageHeight = (int)data["imageHeight"],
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

    public void Dispose()
    {
        while (recent.Last != null) Remove(recent.Last);
        Array.Clear(key, 0, key.Length);
    }
}
