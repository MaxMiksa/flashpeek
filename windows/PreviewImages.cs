using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;

// One cache per disposable selection host. Live requests own leases. A small
// disk-only LRU keeps processed still images available when switching back.
internal sealed class PreviewImages : IDisposable
{
    internal const int ByteLimit = 12 * 1024 * 1024;
    internal static readonly Regex NamePattern = new Regex(@"\Aimage-[0-9a-f]{64}\.(jpg|png)\z");
    private byte[] key;
    private readonly object gate = new object();
    private readonly Dictionary<string, Asset> assets = new Dictionary<string, Asset>(StringComparer.OrdinalIgnoreCase);
    private readonly Dictionary<Key, LinkedListNode<Derivative>> derivatives =
        new Dictionary<Key, LinkedListNode<Derivative>>();
    private readonly LinkedList<Derivative> recent = new LinkedList<Derivative>();
    private readonly bool keepDerivatives, deferReclamation;
    private HashSet<Asset> retired;
    private bool reclaiming, disposed;
    private int cachedBytes;

    internal PreviewImages(bool keepDerivatives = true, bool deferReclamation = false)
    {
        this.keepDerivatives = keepDerivatives;
        this.deferReclamation = deferReclamation;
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
        // References and Removed belong to the cache gate. File operations
        // serialize only with other operations on this asset, never the LRU.
        internal readonly string Path;
        internal FileStream Pin;
        internal bool Created, Removed;
        internal int References;
        internal readonly int Bytes;
        internal Asset(string path, int bytes) { Path = path; Bytes = bytes; }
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
            var owned = Interlocked.Exchange(ref release, null);
            if (owned != null) owned();
        }
    }

    private HMACSHA256 Hasher()
    {
        lock (gate)
        {
            if (disposed) throw new ObjectDisposedException("PreviewImages");
            return new HMACSHA256(Secret());
        }
    }

    private string Digest(Stream stream)
    {
        using (var hash = Hasher()) return Hex(hash.ComputeHash(stream));
    }

    private static string Hex(byte[] bytes) { return BitConverter.ToString(bytes).Replace("-", "").ToLowerInvariant(); }

    internal Lease Stage(string root, string kind, byte[] bytes, string temp)
    {
        string digest;
        int length;
        if (temp == null)
        {
            using (var hash = Hasher()) digest = Hex(hash.ComputeHash(bytes));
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

        string path = Path.GetFullPath(Path.Combine(root, "image-" + digest + "." + kind));
        for (;;)
        {
            Asset asset;
            lock (gate)
            {
                if (disposed) throw new ObjectDisposedException("PreviewImages");
                if (!assets.TryGetValue(path, out asset)) assets.Add(path, asset = new Asset(path, length));
            }
            lock (asset)
            {
                lock (gate)
                {
                    if (disposed) throw new ObjectDisposedException("PreviewImages");
                    if (asset.Removed) continue;
                }
                try
                {
                    if (asset.Pin == null) using (PreviewOverview.PinParents(path))
                    {
                        if (asset.Created) asset.Pin = Reopen(asset, digest);
                        if (asset.Pin == null)
                        {
                            if (temp != null)
                            {
                                File.Move(temp, path);
                                asset.Created = true;
                            }
                            else using (var stream = new FileStream(path, FileMode.CreateNew, FileAccess.Write, FileShare.None))
                            {
                                asset.Created = true;
                                stream.Write(bytes, 0, bytes.Length);
                            }
                            // Never allow an external writer or delete to change
                            // the bytes while a staged name has a live lease.
                            asset.Pin = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 1);
                        }
                    }
                    if (temp != null) File.Delete(temp);
                    lock (gate) return Retain(asset);
                }
                catch
                {
                    // CreateNew/Move may reject an untracked collision. Never
                    // adopt or delete a file we did not create.
                    if (!asset.Created) lock (gate) Forget(asset);
                    throw;
                }
            }
        }
    }

    private FileStream Reopen(Asset asset, string digest)
    {
        FileStream pin;
        try { pin = new FileStream(asset.Path, FileMode.Open, FileAccess.Read, FileShare.Read, 4096); }
        catch (FileNotFoundException) { return null; }
        try
        {
            PreviewEdit.Version version;
            // A failed delete drops our old pin. The path alone does not
            // prove it still contains the validated raster we staged.
            if ((File.GetAttributes(asset.Path) & FileAttributes.ReparsePoint) != 0 ||
                !PreviewEdit.IsLocalHandle(pin, asset.Path, out version) || version.Links != 1 ||
                version.Length != asset.Bytes || Digest(pin) != digest) throw new IOException("Staged image changed.");
            return pin;
        }
        catch { pin.Dispose(); throw; }
    }

    // Called with gate held; no file operations or retry delays under it.
    private Lease Retain(Asset asset)
    {
        asset.References++;
        return new Lease(Path.GetFileName(asset.Path), asset.Bytes, () => Release(asset));
    }

    private void Release(Asset asset)
    {
        bool start = false;
        lock (gate)
        {
            if (--asset.References != 0) return;
            if (deferReclamation && !disposed)
            {
                if (retired == null) retired = new HashSet<Asset>();
                retired.Add(asset);
                if (reclaiming) return;
                reclaiming = start = true;
            }
        }
        if (start) Task.Run((Func<Task>)ReclaimDeferred);
        else if (deferReclamation) ReclaimOnce(asset);
        else
        {
            try { PreviewRequest.RetryTransientCleanup(() => Reclaim(asset)); }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
    }

    private void Forget(Asset asset)
    {
        assets.Remove(asset.Path);
        asset.Removed = true;
    }

    private void Reclaim(Asset asset)
    {
        lock (asset)
        {
            lock (gate) if (asset.Removed || asset.References != 0) return;
            if (asset.Pin != null) { asset.Pin.Dispose(); asset.Pin = null; }
            if (asset.Created)
                using (PreviewOverview.PinParents(asset.Path)) File.Delete(asset.Path);
            // Keep a failed deletion tracked. A subsequent Stage can re-pin
            // verified bytes, or recreate them if a later cleanup removed them.
            lock (gate) Forget(asset);
        }
    }

    // Return true only for a transient error worth retrying.
    private bool ReclaimOnce(Asset asset)
    {
        try { Reclaim(asset); }
        catch (IOException error)
        {
            int code = error.HResult & 0xffff;
            return code == 32 || code == 33;
        }
        catch (UnauthorizedAccessException) { }
        return false;
    }

    private async Task ReclaimDeferred()
    {
        var retry = new Dictionary<Asset, int>();
        for (;;)
        {
            lock (gate)
            {
                if (disposed || retired.Count == 0 && retry.Count == 0) { reclaiming = false; return; }
                foreach (var asset in retired) retry[asset] = 0;
                retired.Clear();
            }
            var next = new Dictionary<Asset, int>();
            foreach (var item in retry)
                if (ReclaimOnce(item.Key) && item.Value < 5) next.Add(item.Key, item.Value + 1);
            retry = next;
            if (retry.Count != 0) await Task.Delay(25).ConfigureAwait(false);
        }
    }

    internal Lease Find(string root, Key key, Dictionary<string, object> data)
    {
        string basePath = Path.GetFullPath(root);
        LinkedListNode<Derivative> entry;
        Lease retained;
        string path;
        lock (gate)
        {
            if (disposed || !derivatives.TryGetValue(key, out entry)) return null;
            path = Path.Combine(basePath, entry.Value.Image.Name);
            Asset asset;
            if (!assets.TryGetValue(path, out asset) || asset.References == 0) return null;
            recent.Remove(entry);
            recent.AddFirst(entry);
            retained = Retain(asset);
        }
        bool valid = false;
        try { valid = File.Exists(path) && (File.GetAttributes(path) & FileAttributes.ReparsePoint) == 0; }
        finally
        {
            if (!valid)
            {
                Lease evicted = null;
                lock (gate) if (entry.List != null) evicted = Remove(entry);
                if (evicted != null) evicted.Dispose();
                retained.Dispose();
            }
        }
        if (!valid) return null;
        var cached = entry.Value;
        data["width"] = cached.Width; data["height"] = cached.Height;
        data["imageWidth"] = cached.ImageWidth; data["imageHeight"] = cached.ImageHeight;
        if (cached.StillOnly) data["stillOnly"] = true;
        if (cached.PageCount > 0) data["pageCount"] = cached.PageCount;
        return retained;
    }

    internal void Remember(string root, Key key, Lease image, Dictionary<string, object> data)
    {
        if (!keepDerivatives) return;
        string path = Path.GetFullPath(Path.Combine(root, image.Name));
        object pages;
        var derivative = new Derivative {
            Key = key,
            Width = (int)data["width"], Height = (int)data["height"],
            ImageWidth = (int)data["imageWidth"], ImageHeight = (int)data["imageHeight"],
            StillOnly = data.ContainsKey("stillOnly"),
            PageCount = data.TryGetValue("pageCount", out pages) ? (int)pages : 0
        };
        var evicted = new List<Lease>();
        lock (gate)
        {
            Asset asset;
            if (disposed || !assets.TryGetValue(path, out asset) || asset.References == 0) return;
            derivative.Image = Retain(asset);
            LinkedListNode<Derivative> older;
            if (derivatives.TryGetValue(key, out older)) evicted.Add(Remove(older));
            derivatives.Add(key, recent.AddFirst(derivative));
            cachedBytes += image.Bytes;
            while (recent.Count > 8 || cachedBytes > 32 * 1024 * 1024) evicted.Add(Remove(recent.Last));
        }
        foreach (var lease in evicted) lease.Dispose();
    }

    private Lease Remove(LinkedListNode<Derivative> entry)
    {
        recent.Remove(entry);
        derivatives.Remove(entry.Value.Key);
        cachedBytes -= entry.Value.Image.Bytes;
        return entry.Value.Image;
    }

    internal void ClearIdleCache()
    {
        Lease[] leases;
        lock (gate)
        {
            if (recent.Count == 0) return;
            leases = new Lease[recent.Count];
            for (int i = 0; i < leases.Length; ++i) leases[i] = Remove(recent.Last);
        }
        foreach (var lease in leases) lease.Dispose();
    }

    public void Dispose()
    {
        lock (gate)
        {
            if (disposed) return;
            disposed = true;
            if (key != null) Array.Clear(key, 0, key.Length);
            if (retired != null) retired.Clear();
        }
        ClearIdleCache();
        // Final pass for inactive assets, including those a reader occupied
        // earlier. Never wait for the background retry schedule on close.
        var remaining = new List<Asset>();
        lock (gate)
            foreach (var asset in assets.Values)
                if (asset.References == 0) remaining.Add(asset);
        foreach (var asset in remaining) ReclaimOnce(asset);
    }
}
