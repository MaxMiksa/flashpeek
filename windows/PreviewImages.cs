using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;
using System.Security.Cryptography;
using System.Security.AccessControl;
using System.Security.Principal;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Threading.Tasks;

// One cache per disposable selection host. Live requests own leases. A small
// disk-only raster LRU also retains bounded video probe metadata.
internal class PreviewImages : IDisposable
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
        private readonly PreviewEdit.Version version;
        private readonly long change;
        private readonly string mode, path;

        internal Key(PreviewEdit.Version version, string mode, string path = null, long change = 0)
        {
            this.version = version;
            this.change = change;
            this.mode = mode;
            this.path = path;
        }

        public bool Equals(Key other)
        {
            return version.Equals(other.version) && change == other.change && mode == other.mode &&
                String.Equals(path, other.path, StringComparison.OrdinalIgnoreCase);
        }

        public override bool Equals(object other) { return other is Key && Equals((Key)other); }

        public override int GetHashCode()
        {
            unchecked { return (((int)version.Volume * 397 ^ (int)version.IndexLow) * 397 ^
                change.GetHashCode()) * 397 ^ (mode == null ? 0 : mode.GetHashCode()) ^
                (path == null ? 0 : StringComparer.OrdinalIgnoreCase.GetHashCode(path)); }
        }
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct BasicInfo
    {
        internal long CreationTime, LastAccessTime, LastWriteTime, ChangeTime;
        internal uint Attributes;
    }

    [DllImport("kernel32.dll")]
    private static extern bool GetFileInformationByHandleEx(SafeFileHandle handle, int kind,
        out BasicInfo info, uint size);

    // Last-write time can be explicitly restored. Use the filesystem's change
    // time as well, and bypass the fast path when it is unavailable.
    internal static long ChangeTime(FileStream file)
    {
        BasicInfo info;
        return GetFileInformationByHandleEx(file.SafeFileHandle, 0, out info, 40) ? info.ChangeTime : 0;
    }

    private sealed class Derivative
    {
        internal Key Key;
        internal Lease Image;
        internal string Root;
        internal int Width, Height, ImageWidth, ImageHeight, PageCount;
        internal bool StillOnly;
        internal Dictionary<string, object> Media;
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
    { return Stage(root, kind, bytes, temp, null, 0, null, false); }

    internal Lease StageSource(string root, string staging, string kind, FileStream source, int length, Func<bool> current)
    {
        if (length <= 0 || length > ByteLimit) throw new IOException("Invalid source image length.");
        string temp = null;
        using (PreviewOverview.PinParents(Path.Combine(staging, "direct.tmp")))
        try
        {
            string digest;
            using (var hash = Hasher())
            using (var copy = NewRasterCopy(staging, out temp))
            {
                var buffer = new byte[Math.Min(65536, length)];
                for (int left = length; left != 0;)
                {
                    if (!current()) return null;
                    int count = source.Read(buffer, 0, Math.Min(left, buffer.Length));
                    if (count == 0) return null;
                    copy.Write(buffer, 0, count);
                    hash.TransformBlock(buffer, 0, count, buffer, 0);
                    left -= count;
                }
                if (source.Length != length || !current()) return null;
                hash.TransformFinalBlock(buffer, 0, 0);
                digest = Hex(hash.Hash);
            }
            // Reopen and authenticate the moved copy before leasing it.
            var lease = Stage(root, kind, null, temp, digest, length, null,
                String.Equals(Path.GetFullPath(root), Path.GetDirectoryName(staging), StringComparison.OrdinalIgnoreCase));
            temp = null;
            return lease;
        }
        finally { if (temp != null) DeleteDiskTemp(temp, pin: false); }
    }

    private Lease Stage(string root, string kind, byte[] bytes, string temp, string verifiedDigest, int verifiedLength,
        Func<FileStream, bool> verify, bool rootPinned)
    {
        string digest;
        int length;
        if (verifiedDigest != null)
        {
            digest = verifiedDigest;
            length = verifiedLength;
        }
        else if (temp == null)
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
                    if (verify != null && asset.Pin != null)
                    {
                        asset.Pin.Position = 0;
                        if (!verify(asset.Pin)) throw new IOException("Staged derivative changed.");
                    }
                    if (asset.Pin == null) using (rootPinned ? null : PreviewOverview.PinParents(path))
                    {
                        if (asset.Created) asset.Pin = Reopen(asset, digest, verify);
                        if (asset.Pin == null)
                        {
                            if (temp != null)
                            {
                                File.Move(temp, path);
                                asset.Created = true;
                                temp = null;
                            }
                            else using (var stream = new FileStream(path, FileMode.CreateNew, FileAccess.Write, FileShare.None))
                            {
                                asset.Created = true;
                                stream.Write(bytes, 0, bytes.Length);
                            }
                            // Never allow an external writer or delete to change
                            // the bytes while a staged name has a live lease.
                            asset.Pin = verifiedDigest == null
                                ? new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read, 1)
                                : Reopen(asset, digest, verify);
                            if (asset.Pin == null) throw new IOException("Staged derivative disappeared.");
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
                    else if (verifiedDigest != null && asset.Pin == null) ReclaimOnce(asset);
                    throw;
                }
            }
        }
    }

    private FileStream Reopen(Asset asset, string digest, Func<FileStream, bool> verify)
    {
        FileStream pin;
        try { pin = PreviewLinkedFile.OpenLocal(asset.Path, FileAccess.Read, FileShare.Read); }
        catch (FileNotFoundException) { return null; }
        try
        {
            PreviewEdit.Version version;
            // A failed delete drops our old pin. The path alone does not
            // prove it still contains the validated raster we staged.
            if (!PreviewEdit.IsLocalHandle(pin, asset.Path, out version) || version.Links != 1 ||
                version.Length != asset.Bytes || (verify == null ? Digest(pin) != digest : !verify(pin)))
                throw new IOException("Staged image changed.");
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
        Lease image;
        TryFind(root, key, data, out image);
        return image;
    }

    internal bool TryFind(string root, Key key, Dictionary<string, object> data, out Lease retained)
    {
        string basePath = Path.GetFullPath(root);
        LinkedListNode<Derivative> entry;
        retained = null;
        string path = null;
        lock (gate)
        {
            if (disposed || !derivatives.TryGetValue(key, out entry) ||
                !String.Equals(basePath, entry.Value.Root, StringComparison.OrdinalIgnoreCase)) return false;
            if (entry.Value.Image != null)
            {
                path = Path.Combine(basePath, entry.Value.Image.Name);
                Asset asset;
                if (!assets.TryGetValue(path, out asset) || asset.References == 0) return false;
                retained = Retain(asset);
            }
            recent.Remove(entry);
            recent.AddFirst(entry);
        }
        bool valid = false;
        try
        {
            valid = path == null || (File.GetAttributes(path) & (FileAttributes.ReparsePoint |
                FileAttributes.Directory | FileAttributes.Device | PreviewRequest.Cloud)) == 0;
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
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
        if (!valid) { retained = null; return false; }
        var cached = entry.Value;
        if (cached.Image != null)
        {
            data["width"] = cached.Width; data["height"] = cached.Height;
            data["imageWidth"] = cached.ImageWidth; data["imageHeight"] = cached.ImageHeight;
        }
        if (cached.StillOnly) data["stillOnly"] = true;
        if (cached.PageCount > 0) data["pageCount"] = cached.PageCount;
        if (cached.Media != null) data["media"] = new Dictionary<string, object>(cached.Media);
        return true;
    }

    internal void Remember(string root, Key key, Lease image, Dictionary<string, object> data)
    {
        if (!keepDerivatives) return;
        string basePath = Path.GetFullPath(root);
        object pages, media;
        var derivative = new Derivative {
            Key = key, Root = basePath,
            Width = image == null ? 0 : (int)data["width"], Height = image == null ? 0 : (int)data["height"],
            ImageWidth = image == null ? 0 : (int)data["imageWidth"], ImageHeight = image == null ? 0 : (int)data["imageHeight"],
            StillOnly = data.ContainsKey("stillOnly"),
            Media = data.TryGetValue("media", out media) ?
                new Dictionary<string, object>((Dictionary<string, object>)media) : null,
            PageCount = data.TryGetValue("pageCount", out pages) ? (int)pages : 0
        };
        var evicted = new List<Lease>();
        lock (gate)
        {
            if (disposed) return;
            if (image != null)
            {
                Asset asset;
                if (!assets.TryGetValue(Path.Combine(basePath, image.Name), out asset) || asset.References == 0) return;
                derivative.Image = Retain(asset);
                cachedBytes += image.Bytes;
            }
            LinkedListNode<Derivative> older;
            if (derivatives.TryGetValue(key, out older)) evicted.Add(Remove(older));
            derivatives.Add(key, recent.AddFirst(derivative));
            while (recent.Count > 8 || cachedBytes > 32 * 1024 * 1024) evicted.Add(Remove(recent.Last));
        }
        foreach (var lease in evicted) if (lease != null) lease.Dispose();
    }

    private Lease Remove(LinkedListNode<Derivative> entry)
    {
        recent.Remove(entry);
        derivatives.Remove(entry.Value.Key);
        if (entry.Value.Image != null) cachedBytes -= entry.Value.Image.Bytes;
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
        foreach (var lease in leases) if (lease != null) lease.Dispose();
    }

    internal bool HasIdleWork
    {
        get { lock (gate) return reclaiming || Volatile.Read(ref writing) != 0; }
    }


    // The disk backend has no live index, held handle or timer. L1 and the
    // request assets above remain strictly scoped to the staging root.
    private const int DiskEntries = 512;
    private const long DiskBytes = 256L << 20;
    private const int HeaderBytes = 9 * 4, TagBytes = 32;
    private static int writing;
    protected virtual int DiskEntryLimit { get { return DiskEntries; } }

    internal sealed class DiskKey
    {
        internal readonly byte[] Identity;
        internal readonly string Mode, Extension;
        internal readonly int Page;
        internal DiskKey(byte[] identity, string mode, string extension, int page)
        { Identity = identity; Mode = mode; Extension = extension; Page = page; }
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct FileIdInfo { internal ulong Volume, Low, High; }

    [DllImport("kernel32.dll")]
    private static extern bool GetFileInformationByHandleEx(SafeFileHandle handle, int kind,
        out FileIdInfo info, uint size);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)]
    private static extern bool GetVolumeInformationByHandleW(SafeFileHandle handle, IntPtr name, uint nameSize,
        IntPtr serial, IntPtr component, IntPtr flags, StringBuilder fs, uint fsSize);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool MoveFileEx(string from, string to, uint flags);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern SafeFileHandle ReOpenFile(SafeFileHandle original, uint access, uint share, uint flags);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool SetFileTime(SafeFileHandle handle, IntPtr created, IntPtr accessed, ref long modified);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern SafeFileHandle CreateFile(string path, uint access, uint share, IntPtr security,
        uint creation, uint flags, IntPtr template);

    [DllImport("kernel32.dll")]
    private static extern bool GetFileInformationByHandle(SafeFileHandle handle, out PreviewEdit.Version version);

    [DllImport("advapi32.dll")]
    private static extern uint GetSecurityInfo(SafeFileHandle handle, uint type, uint information,
        out IntPtr owner, IntPtr group, out IntPtr dacl, IntPtr sacl, out IntPtr descriptor);

    [DllImport("advapi32.dll")]
    private static extern uint GetSecurityDescriptorLength(IntPtr descriptor);

    [DllImport("kernel32.dll")]
    private static extern IntPtr LocalFree(IntPtr memory);

    private static void CommitDiskFile(string temporary, string destination)
    {
        // Unlike ReplaceFile, this does not inherit the old destination ACL.
        if (!MoveFileEx(temporary, destination, 1 | 8))
            throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
    }

    private static bool Enabled { get { return Environment.GetEnvironmentVariable("FLASHPEEK_DISABLE_DERIVATIVE_CACHE") != "1"; } }

    internal static DiskKey Identify(FileStream source, PreviewEdit.Version version, long change,
        string path, string mode, string recipe, int page = 0, string extension = "")
    {
        if (!Enabled || change <= 0 || version.Links == 0) return null;
        var fs = new StringBuilder(16);
        FileIdInfo id;
        if (!GetVolumeInformationByHandleW(source.SafeFileHandle, IntPtr.Zero, 0, IntPtr.Zero, IntPtr.Zero,
            IntPtr.Zero, fs, 16) || (fs.ToString() != "NTFS" && fs.ToString() != "ReFS") ||
            !GetFileInformationByHandleEx(source.SafeFileHandle, 18, out id, 24) || (id.Low == 0 && id.High == 0))
            return null;
        using (var stream = new MemoryStream())
        using (var record = new BinaryWriter(stream))
        {
            record.Write("FlashPeek/derivative/v1");
            record.Write(PreviewBuild.Version);
            record.Write(mode); record.Write(recipe); record.Write(page); record.Write(extension);
            // Include the spelling as well as the file identity; renames and
            // distinct hard-link names cannot inherit a cache hit.
            record.Write(path);
            record.Write(id.Volume); record.Write(id.Low); record.Write(id.High); record.Write(version.Volume);
            record.Write(version.Length); record.Write(version.CreatedHigh); record.Write(version.CreatedLow);
            record.Write(version.WriteHigh); record.Write(version.WriteLow); record.Write(change);
            record.Write((uint)version.Attributes); record.Write(version.Links);
            return new DiskKey(stream.ToArray(), mode, extension, page);
        }
    }

    protected virtual string DiskRoot()
    {
        string local = Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData);
        // The old generation can contain files owned by the token's default group.
        return local.Length == 0 ? null : Path.Combine(local, "FlashPeek", "cache", "derivatives", "v2");
    }

    private static bool DiskError(Exception error)
    {
        return error is IOException || error is UnauthorizedAccessException || error is CryptographicException ||
            error is System.Security.SecurityException || error is ArgumentException || error is NotSupportedException ||
            error is System.ComponentModel.Win32Exception || error is InvalidOperationException;
    }

    private static FileStream OpenDiskFile(string path, FileAccess access = FileAccess.Read, FileShare share = FileShare.Read,
        bool touch = false)
    {
        FileStream stream;
        if (!touch) stream = PreviewLinkedFile.OpenLocal(path, access, share);
        else
        {
            // Open once for data and FILE_WRITE_ATTRIBUTES. Never grant write
            // access to data, follow reparse points, or recall cloud files.
            var handle = CreateFile(path, 0x80000100, (uint)share, IntPtr.Zero, 3, 0x00300000, IntPtr.Zero);
            try
            {
                if (handle.IsInvalid) throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
                stream = new FileStream(handle, FileAccess.Read);
            }
            catch { handle.Dispose(); throw; }
        }
        try
        {
            PreviewEdit.Version actual;
            if (!PreviewEdit.IsLocalHandle(stream, path, out actual) || actual.Links != 1)
                throw new IOException("Unsafe derivative cache file.");
            return stream;
        }
        catch { stream.Dispose(); throw; }
    }

    private static bool PrivateAcl(SafeFileHandle handle, SecurityIdentifier user, bool directory)
    {
        // Read the actual pinned object's OWNER/DACL, not a path reopened
        // for GetAccessControl and not a stale process-local trust decision.
        IntPtr owner, dacl, descriptor;
        if (GetSecurityInfo(handle, 1, 5, out owner, IntPtr.Zero, out dacl, IntPtr.Zero, out descriptor) != 0)
            return false;
        try
        {
            uint length = GetSecurityDescriptorLength(descriptor);
            if (owner == IntPtr.Zero || dacl == IntPtr.Zero || length < 20 || length > 16384) return false;
            var bytes = new byte[(int)length];
            Marshal.Copy(descriptor, bytes, 0, bytes.Length);
            var acl = new RawSecurityDescriptor(bytes, 0);
            if (!user.Equals(acl.Owner) || acl.DiscretionaryAcl == null ||
                (directory && (acl.ControlFlags & ControlFlags.DiscretionaryAclProtected) == 0)) return false;
            foreach (GenericAce entry in acl.DiscretionaryAcl)
            {
                var rule = entry as QualifiedAce;
                if (rule == null || (rule.AceQualifier == AceQualifier.AccessAllowed &&
                    !user.Equals(rule.SecurityIdentifier))) return false;
            }
            return true;
        }
        finally { LocalFree(descriptor); }
    }

    private static void CreateDiskRoot(string path, DirectorySecurity privateAcl)
    {
        if (Directory.Exists(path)) return;
        CreateDiskRoot(Path.GetDirectoryName(path), privateAcl);
        using (PreviewOverview.PinParents(path)) Directory.CreateDirectory(path, privateAcl);
    }

    private sealed class DiskTransaction : IDisposable
    {
        private PreviewOverview.DirectoryPins pins;
        private FileStream mutex;
        private readonly SecurityIdentifier user;
        internal byte[] Secret;
        internal readonly string Root;

        internal DiskTransaction(string root, bool create)
        {
            Root = root;
            if (root == null || !PreviewRequest.IsLocalPath(root)) throw new IOException("Unavailable derivative cache.");
            using (var identity = WindowsIdentity.GetCurrent())
            {
                user = identity.User;
                if (create && !Directory.Exists(root))
                {
                    var acl = new DirectorySecurity();
                    acl.SetOwner(user);
                    acl.SetAccessRuleProtection(true, false);
                    acl.AddAccessRule(new FileSystemAccessRule(user, FileSystemRights.FullControl,
                        InheritanceFlags.ContainerInherit | InheritanceFlags.ObjectInherit, PropagationFlags.None,
                        AccessControlType.Allow));
                    CreateDiskRoot(root, acl);
                }
                try
                {
                    string lockPath = Path.Combine(root, "gate");
                    pins = PreviewOverview.PinParents(root);
                    var directory = CreateFile(root, 0x00020080, 1, IntPtr.Zero, 3, 0x02300000, IntPtr.Zero);
                    pins.Handles.Push(directory);
                    PreviewEdit.Version version;
                    if (directory.IsInvalid || !GetFileInformationByHandle(directory, out version) ||
                        (version.Attributes & (FileAttributes.Directory | FileAttributes.ReparsePoint |
                            FileAttributes.Device | PreviewRequest.Cloud)) != FileAttributes.Directory ||
                        !PrivateAcl(directory, user, directory: true)) throw new IOException("Unsafe cache ACL.");
                    try { mutex = OpenDiskFile(lockPath, FileAccess.ReadWrite, FileShare.None); }
                    catch (FileNotFoundException)
                    {
                        if (!create) throw;
                        mutex = CreatePrivateFile(lockPath, FileSystemRights.Read | FileSystemRights.Write);
                    }
                }
                catch { Dispose(); throw; }
            }
        }

        internal FileStream CreatePrivateFile(string path, FileSystemRights rights)
        {
            // A directory's inheritable DACL does not supply the new file's owner.
            // Supply both at creation, before writing any key or derivative bytes.
            var acl = new FileSecurity();
            acl.SetOwner(user);
            acl.SetAccessRuleProtection(true, false);
            acl.AddAccessRule(new FileSystemAccessRule(user, FileSystemRights.FullControl, AccessControlType.Allow));
            return new FileStream(path, FileMode.CreateNew, rights | FileSystemRights.Synchronize,
                FileShare.None, 4096, FileOptions.None, acl);
        }

        internal bool LoadSecret(bool create)
        {
            string path = Path.Combine(Root, "key"), temporary = Path.Combine(Root, "write.tmp");
            try
            {
                using (var input = OpenPrivate(path))
                {
                    if (input.Length == 2 * TagBytes)
                    {
                        var secret = new byte[TagBytes];
                        var check = new byte[TagBytes];
                        using (var hash = SHA256.Create())
                            if (ReadAll(input, secret) && ReadAll(input, check) && EqualTag(hash.ComputeHash(secret), check))
                            { Secret = secret; return true; }
                    }
                }
            }
            catch (FileNotFoundException) { }
            if (!create) return false;
            // Wipe old entries before replacing a missing/corrupt key.
            ClearEntries();
            var fresh = new byte[TagBytes];
            using (var random = RandomNumberGenerator.Create()) random.GetBytes(fresh);
            try
            {
                using (var output = CreatePrivateFile(temporary, FileSystemRights.Write))
                using (var hash = SHA256.Create())
                {
                    output.Write(fresh, 0, fresh.Length);
                    output.Write(hash.ComputeHash(fresh), 0, TagBytes);
                    output.Flush(true);
                }
                CommitDiskFile(temporary, path);
                Secret = fresh;
                return true;
            }
            finally { File.Delete(temporary); }
        }

        internal void ClearEntries()
        {
            File.Delete(Path.Combine(Root, "write.tmp"));
            foreach (string path in Directory.EnumerateFiles(Root, "*.entry")) File.Delete(path);
        }

        internal byte[] Id(DiskKey key)
        {
            using (var mac = new HMACSHA256(Secret)) return mac.ComputeHash(key.Identity);
        }

        internal FileStream OpenPrivate(string path, bool touch = false)
        {
            var stream = OpenDiskFile(path, touch: touch);
            try
            {
                if (!PrivateAcl(stream.SafeFileHandle, user, directory: false)) throw new IOException("Unsafe cache file ACL.");
                return stream;
            }
            catch { stream.Dispose(); throw; }
        }

        public void Dispose()
        {
            if (Secret != null) Array.Clear(Secret, 0, Secret.Length);
            if (mutex != null) mutex.Dispose();
            if (pins != null) pins.Dispose();
        }
    }

    internal bool ClearDiskCache()
    {
        try
        {
            string root = DiskRoot();
            if (root == null || !Directory.Exists(root)) return true;
            using (var disk = new DiskTransaction(root, true))
            {
                disk.ClearEntries();
                File.Delete(Path.Combine(root, "key"));
            }
            return true;
        }
        catch (Exception e) { if (!DiskError(e)) throw; return false; }
    }

    private static bool ReadAll(Stream stream, byte[] bytes)
    {
        for (int n = 0; n < bytes.Length;)
        {
            int read = stream.Read(bytes, n, bytes.Length - n);
            if (read == 0) return false;
            n += read;
        }
        return true;
    }

    private static bool EqualTag(byte[] first, byte[] second)
    {
        int diff = 0;
        for (int i = 0; i < TagBytes; i++) diff |= first[i] ^ second[i];
        return diff == 0;
    }

    private static bool Transfer(Stream input, Stream output, CryptoStream signed, int length, Func<bool> current)
    {
        if (length == 0) return true;
        var buffer = new byte[Math.Min(65536, length)];
        while (length != 0 && current())
        {
            int count = input.Read(buffer, 0, Math.Min(length, buffer.Length));
            if (count == 0) return false;
            if (output != null) output.Write(buffer, 0, count);
            signed.Write(buffer, 0, count);
            length -= count;
        }
        return length == 0;
    }

    private static int Int(Dictionary<string, object> data, string name)
    {
        object value;
        return data.TryGetValue(name, out value) && value is int ? (int)value : 0;
    }

    // Only bounded render/probe values are serialized. The staged name,
    // source path, stream URL and playback authorization are not fields.
    private static byte[] Header(Lease asset, Dictionary<string, object> data)
    {
        object value;
        var media = data.TryGetValue("media", out value) ? (Dictionary<string, object>)value : null;
        using (var bytes = new MemoryStream(HeaderBytes))
        using (var record = new BinaryWriter(bytes))
        {
            int format = asset == null ? 0 : asset.Name.EndsWith(".png", StringComparison.Ordinal) ? 1 : 2;
            record.Write((asset == null ? 0 : asset.Bytes) | (format << 24) |
                (data.ContainsKey("stillOnly") ? 1 << 26 : 0));
            record.Write(Int(data, "width")); record.Write(Int(data, "height"));
            record.Write(Int(data, "imageWidth")); record.Write(Int(data, "imageHeight"));
            record.Write(Int(data, "pageCount")); record.Write(media == null ? 0 : Int(media, "durationMs"));
            record.Write(media == null ? 0 : Int(media, "width")); record.Write(media == null ? 0 : Int(media, "height"));
            return bytes.ToArray();
        }
    }

    private static bool DecodeHeader(DiskKey key, byte[] header, Stream image, Func<bool> current,
        Dictionary<string, object> data, out string kind)
    {
        using (var record = new BinaryReader(new MemoryStream(header, false)))
        {
            int packed = record.ReadInt32(), length = packed & 0xffffff, format = (packed >> 24) & 3;
            kind = format == 1 ? "png" : format == 2 ? "jpg" : null;
            int w = record.ReadInt32(), h = record.ReadInt32(), dw = record.ReadInt32(), dh = record.ReadInt32();
            int pages = record.ReadInt32(), duration = record.ReadInt32(), mw = record.ReadInt32(), mh = record.ReadInt32();
            bool video = key.Mode == "video";
            if (length == 0 ? (!video || kind != null || duration == 0) :
                (kind == null || (video || MediaWorker.OutputKind(key.Mode) == "jpg") && kind != "jpg")) return false;
            if (key.Mode == "pdf" ? pages < key.Page || pages > 20000 : pages != 0) return false;
            if (duration != 0)
            {
                if (!video || duration < 1 || duration > 604800000 || mw < 1 || mh < 1 || mw > 4096 ||
                    mh > 4096 || mw * mh > 9000000) return false;
                var media = new Dictionary<string, object> { { "kind", "video" }, { "durationMs", duration },
                    { "width", mw }, { "height", mh }, { "asset", "media." + key.Extension } };
                if (length != 0) media["cover"] = true;
                data["media"] = media;
            }
            if (length == 0) return true;
            uint actualWidth, actualHeight;
            bool exif, animated;
            image.Position = 0;
            if (w < 1 || h < 1 || dw < 1 || dh < 1 || dw > w || dh > h || dw > 2048 || dh > 2048 ||
                dw * dh > 3000000 || !MediaWorker.WithinSourcePixels(video ? "poster" : key.Mode, (uint)w, (uint)h) ||
                (key.Mode == "pptx" && (kind != "png" || dw > 1024 || dh > 1024 || length > 4 << 20)) ||
                !PreviewRequest.ImageDimensions(image, length, kind, current, out actualWidth, out actualHeight, out exif,
                    out animated) || exif || animated || actualWidth != dw || actualHeight != dh) return false;
            data["width"] = w; data["height"] = h; data["imageWidth"] = dw; data["imageHeight"] = dh;
            if (pages > 0) data["pageCount"] = pages;
            if ((packed & (1 << 26)) != 0) data["stillOnly"] = true;
            return true;
        }
    }

    internal bool TryDisk(string root, string staging, DiskKey key, Dictionary<string, object> data,
        Func<bool> current, out Lease asset)
    {
        FileStream unused;
        return TryDisk(root, staging, key, data, current, false, out asset, out unused);
    }

    internal bool TryDisk(string root, string staging, DiskKey key, Dictionary<string, object> data,
        Func<bool> current, bool directCover, out Lease asset, out FileStream cover)
    {
        asset = null;
        cover = null;
        if (key == null || !Enabled || !current()) return false;
        var checkedData = new Dictionary<string, object>();
        try
        {
            using (var disk = new DiskTransaction(DiskRoot(), false))
            {
                if (!disk.LoadSecret(false)) return false;
                var id = disk.Id(key);
                string path = Path.Combine(disk.Root, Hex(id) + ".entry");
                using (var input = disk.OpenPrivate(path, touch: true))
                using (var mac = new HMACSHA256(disk.Secret))
                using (var signed = new CryptoStream(Stream.Null, mac, CryptoStreamMode.Write))
                {
                    var header = new byte[HeaderBytes];
                    long length = input.Length - HeaderBytes - TagBytes;
                    if (length < 0 || input.Length > ByteLimit || !ReadAll(input, header) ||
                        (BitConverter.ToInt32(header, 0) & 0xffffff) != length) return false;
                    signed.Write(id, 0, id.Length);
                    signed.Write(header, 0, header.Length);
                    string temp = null, kind;
                    using (length == 0 ? null : PreviewOverview.PinParents(Path.Combine(staging, "disk.tmp")))
                    {
                        try
                        {
                            var expected = new byte[TagBytes];
                            using (var output = length == 0 ? null : NewRasterCopy(staging, out temp))
                            {
                                if (!Transfer(input, output, signed, (int)length, current)) return false;
                                signed.FlushFinalBlock();
                                if (!ReadAll(input, expected) || !EqualTag(mac.Hash, expected) ||
                                    !DecodeHeader(key, header, output, current, checkedData, out kind)) return false;
                            }
                            // Touch the very handle we authenticated, before
                            // handing off the raster to the request lease.
                            long touched = DateTime.UtcNow.ToFileTimeUtc();
                            if (!SetFileTime(input.SafeFileHandle, IntPtr.Zero, IntPtr.Zero, ref touched) || !current()) return false;
                            if (temp != null)
                            {
                                // Reuse the authenticated tag as the proof for
                                // the moved copy. No third pass to compute an
                                // independent payload digest before the move.
                                Func<FileStream, bool> verify = raster =>
                                    VerifyCopy(raster, disk.Secret, id, header, expected, (int)length, current);
                                if (directCover && checkedData.ContainsKey("media"))
                                    cover = StageDiskCover(staging, temp, (int)length, verify);
                                else
                                {
                                    string name;
                                    using (var hash = Hasher()) name = Hex(hash.ComputeHash(expected));
                                    asset = Stage(root, kind, null, temp, name, (int)length, verify,
                                        String.Equals(Path.GetFullPath(root), Path.GetDirectoryName(staging), StringComparison.OrdinalIgnoreCase));
                                }
                                temp = null;
                            }
                        }
                        finally { if (temp != null) DeleteDiskTemp(temp, pin: false); }
                    }
                }
            }
            foreach (var item in checkedData) data[item.Key] = item.Value;
            return true;
        }
        catch (Exception e) { if (!DiskError(e)) throw; return false; }
    }

    private static FileStream NewRasterCopy(string staging, out string path)
    {
        string candidate = Path.Combine(staging, "raster-" + Guid.NewGuid().ToString("N") + ".tmp");
        var output = new FileStream(candidate, FileMode.CreateNew, FileAccess.ReadWrite, FileShare.None);
        path = candidate;
        return output;
    }

    private static bool VerifyCopy(FileStream raster, byte[] secret, byte[] id, byte[] header, byte[] tag,
        int length, Func<bool> current)
    {
        if (raster.Length != length) return false;
        using (var mac = new HMACSHA256(secret))
        using (var signed = new CryptoStream(Stream.Null, mac, CryptoStreamMode.Write))
        {
            signed.Write(id, 0, id.Length);
            signed.Write(header, 0, header.Length);
            if (!Transfer(raster, null, signed, length, current)) return false;
            signed.FlushFinalBlock();
            return EqualTag(mac.Hash, tag);
        }
    }

    private static FileStream StageDiskCover(string staging, string temp, int length, Func<FileStream, bool> verify)
    {
        string target = Path.Combine(staging, "media-cover.jpg");
        File.Move(temp, target);
        FileStream pin = null;
        try
        {
            pin = OpenDiskFile(target);
            if (pin.Length != length || !verify(pin)) throw new IOException("Staged cover changed.");
            var validated = pin;
            pin = null;
            return validated;
        }
        catch
        {
            if (pin != null) pin.Dispose();
            DeleteDiskTemp(target, pin: false);
            throw;
        }
    }

    private static void DeleteDiskTemp(string path, bool pin)
    {
        try { using (pin ? PreviewOverview.PinParents(path) : null) File.Delete(path); }
        catch (Exception e) { if (!DiskError(e)) throw; }
    }

    internal void PersistAfterPublish(string root, DiskKey key, Lease asset, Dictionary<string, object> data)
    {
        if (key == null || !Enabled || Interlocked.CompareExchange(ref writing, 1, 0) != 0) return;
        Lease pin = null;
        bool queued = false;
        try
        {
            if (asset != null)
            {
                lock (gate)
                {
                    Asset owned;
                    if (disposed || !assets.TryGetValue(Path.Combine(root, asset.Name), out owned) || owned.References == 0) return;
                    pin = Retain(owned);
                }
            }
            var header = Header(pin, data);
            queued = ThreadPool.QueueUserWorkItem(_ =>
            {
                try { StoreDisk(root, key, pin, header); }
                finally
                {
                    try { if (pin != null) pin.Dispose(); }
                    finally { Volatile.Write(ref writing, 0); }
                }
            });
        }
        finally
        {
            if (!queued)
            {
                try { if (pin != null) pin.Dispose(); }
                finally { Volatile.Write(ref writing, 0); }
            }
        }
    }

    internal void StoreDisk(string root, DiskKey key, Lease asset, Dictionary<string, object> data)
    { StoreDisk(root, key, asset, Header(asset, data)); }

    private FileStream OpenPublished(string root, Lease lease)
    {
        Asset asset;
        lock (gate)
            if (!assets.TryGetValue(Path.Combine(root, lease.Name), out asset) || asset.References == 0)
                throw new IOException("Derivative lease ended.");
        lock (asset)
        {
            if (asset.Pin == null) throw new IOException("Derivative is no longer pinned.");
            // Read the verified object, not a fresh lookup by pathname.
            var handle = ReOpenFile(asset.Pin.SafeFileHandle, 0x80000000, 1, 0);
            try
            {
                if (handle.IsInvalid) throw new System.ComponentModel.Win32Exception(Marshal.GetLastWin32Error());
                return new FileStream(handle, FileAccess.Read);
            }
            catch { handle.Dispose(); throw; }
        }
    }

    private void StoreDisk(string root, DiskKey key, Lease asset, byte[] header)
    {
        if (!Enabled || key == null || (asset == null && (key.Mode != "video" || BitConverter.ToInt32(header, 24) <= 0))) return;
        int length = asset == null ? 0 : asset.Bytes;
        long total = HeaderBytes + length + TagBytes;
        if (total > ByteLimit) return;
        try
        {
            using (var disk = new DiskTransaction(DiskRoot(), true))
            {
                if (!disk.LoadSecret(true)) return;
                var id = disk.Id(key);
                string path = Path.Combine(disk.Root, Hex(id) + ".entry"), temp = Path.Combine(disk.Root, "write.tmp");
                File.Delete(temp);
                var entries = new List<FileInfo>();
                long bytes = total;
                foreach (var entry in new DirectoryInfo(disk.Root).EnumerateFiles("*.entry"))
                {
                    if ((entry.Attributes & (FileAttributes.ReparsePoint | PreviewRequest.Cloud | FileAttributes.Device)) != 0)
                        throw new IOException("Unsafe cache entry.");
                    if (String.Equals(entry.FullName, path, StringComparison.OrdinalIgnoreCase))
                    {
                        // Count the previous copy during the atomic replacement.
                        bytes += entry.Length;
                        continue;
                    }
                    bytes += entry.Length;
                    entries.Add(entry);
                }
                entries.Sort((a, b) => a.LastWriteTimeUtc.CompareTo(b.LastWriteTimeUtc));
                int limit = DiskEntryLimit;
                for (int i = 0; entries.Count - i >= limit || bytes > DiskBytes; i++)
                {
                    if (i == entries.Count) return;
                    long oldLength = entries[i].Length;
                    entries[i].Delete();
                    bytes -= oldLength;
                }
                try
                {
                    using (var input = asset == null ? null : OpenPublished(root, asset))
                    using (var output = disk.CreatePrivateFile(temp, FileSystemRights.Write))
                    using (var mac = new HMACSHA256(disk.Secret))
                    using (var signed = new CryptoStream(Stream.Null, mac, CryptoStreamMode.Write))
                    {
                        signed.Write(id, 0, id.Length);
                        signed.Write(header, 0, header.Length);
                        output.Write(header, 0, header.Length);
                        if ((input != null && input.Length != length) || !Transfer(input, output, signed, length, () => true)) return;
                        signed.FlushFinalBlock();
                        output.Write(mac.Hash, 0, TagBytes);
                        output.Flush(true);
                    }
                    CommitDiskFile(temp, path);
                }
                finally { DeleteDiskTemp(temp, pin: false); }
            }
        }
        catch (Exception e) { if (!DiskError(e)) throw; }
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
