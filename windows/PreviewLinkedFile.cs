using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

// Read-only source lease. Never pass a redirected path to an edit session
// or to a decoder that reopens the file by name.
internal sealed class PreviewLinkedFile : IDisposable
{
    private const uint OpenExisting = 3, NoFollow = 0x00200000, NoRecall = 0x00100000;
    private const uint BackupSemantics = 0x02000000, ReadAttributes = 0x80, GenericRead = 0x80000000;
    private const uint JunctionTag = 0xA0000003, SymlinkTag = 0xA000000C;
    private const uint GetReparsePoint = 0x000900A8;
    private static readonly Encoding ReparseName = new UnicodeEncoding(false, false, true);
    private DirectoryLease directory;
    internal FileStream Stream { get; private set; }
    internal string ResolvedPath { get { return Source.Path; } }
    internal Identity Source { get; private set; }
    internal PreviewEdit.Version Version { get; private set; }

    private PreviewLinkedFile() { }

    // Reopening can accept an atomic save at the same name, but not a different
    // directory tree. Callers that need the original bytes also check Version.
    internal sealed class Identity
    {
        internal readonly string Path;
        internal readonly DirectoryIdentity Parent;
        internal Identity(string path, DirectoryIdentity parent) { Path = path; Parent = parent; }
    }

    internal sealed class DirectoryIdentity
    {
        internal readonly string Path, Root;
        private readonly string original;
        private readonly string resolvedRoot;
        private readonly PreviewEdit.Version[] names, targets;
        private readonly List<LinkHop> hops;
        private readonly int linkCount, rootCount;

        internal DirectoryIdentity(string original, string path, string root, PreviewEdit.Version[] names,
            PreviewEdit.Version[] targets, int linkCount, List<LinkHop> hops)
        {
            this.original = original;
            Path = path;
            Root = root;
            this.names = names;
            this.targets = targets;
            this.hops = hops;
            this.linkCount = linkCount;
            int suffix = names.Length - linkCount;
            rootCount = targets.Length - suffix;
            if (rootCount <= 0) throw new IOException("Invalid linked directory.");
            resolvedRoot = path;
            for (int i = 0; i < suffix; ++i) resolvedRoot = System.IO.Path.GetDirectoryName(resolvedRoot);
        }

        private static bool Prefix(PreviewEdit.Version[] a, PreviewEdit.Version[] b, int count)
        {
            for (int i = 0; i < count; ++i)
                if (!a[i].SameIdentity(b[i]) ||
                    ((a[i].Attributes ^ b[i].Attributes) & FileAttributes.ReparsePoint) != 0) return false;
            return true;
        }

        internal bool Matches(DirectoryIdentity other)
        {
            return Root == other.Root && Path == other.Path && names.Length == other.names.Length &&
                targets.Length == other.targets.Length && Prefix(names, other.names, names.Length) &&
                Prefix(targets, other.targets, targets.Length) && hops.Count == other.hops.Count;
        }

        internal bool AllowsLink(LinkHop hop, int index)
        {
            return index < hops.Count && hops[index].Matches(hop);
        }

        internal bool Contains(DirectoryIdentity other)
        {
            if (original == other.original) return Matches(other);
            return Root == other.Root && resolvedRoot == other.resolvedRoot && linkCount == other.linkCount &&
                rootCount == other.rootCount && hops.Count == other.hops.Count && Prefix(names, other.names, linkCount) &&
                Prefix(targets, other.targets, rootCount);
        }
    }

    internal struct LinkHop
    {
        internal string Path, Substitute;
        internal uint Tag, Flags;
        internal PreviewEdit.Version Version;
        internal bool Matches(LinkHop other)
        {
            return Path == other.Path && Substitute == other.Substitute && Tag == other.Tag &&
                Flags == other.Flags && Version.SameIdentity(other.Version);
        }
    }

    internal sealed class DirectoryLease : IDisposable
    {
        internal readonly Stack<SafeFileHandle> Pins = new Stack<SafeFileHandle>();
        internal DirectoryIdentity Identity;
        public void Dispose() { while (Pins.Count != 0) Pins.Pop().Dispose(); }
    }

    internal static PreviewLinkedFile TryOpen(string requested, Identity expected = null, DirectoryIdentity scope = null,
        bool reportBusy = false)
    {
        var file = new PreviewLinkedFile();
        bool accepted = false;
        try
        {
            file.directory = TryOpenDirectory(Path.GetDirectoryName(requested), expected == null ? null : expected.Parent, scope, reportBusy);
            if (file.directory == null) return null;
            file.Stream = OpenRead(Path.Combine(file.directory.Identity.Path, Path.GetFileName(requested)));
            PreviewEdit.Version version;
            string path = PreviewEdit.ReadFinalPath(file.Stream, requested.Length + 5, out version);
            if (!PreviewRequest.IsLocalPath(path) || Path.GetDirectoryName(path) != file.directory.Identity.Path ||
                expected != null && path != expected.Path) return null;

            // The resolved parents stay pinned while decoders reopen by name.
            using (var resolved = OpenRead(path))
            {
                PreviewEdit.Version check;
                if (!PreviewEdit.IsLocalHandle(resolved, path, out check) || !version.Equals(check)) return null;
            }
            file.Source = new Identity(path, file.directory.Identity);
            file.Version = version;
            accepted = true;
            return file;
        }
        catch (IOException ex) { if (reportBusy && PreviewEdit.IsSharingViolation(ex)) throw; return null; }
        catch (UnauthorizedAccessException) { return null; }
        finally { if (!accepted) file.Dispose(); }
    }

    internal static DirectoryLease TryOpenDirectory(string requested, DirectoryIdentity expected = null,
        DirectoryIdentity scope = null, bool reportBusy = false)
    {
        if (!PreviewRequest.IsLocalPath(requested)) return null;
        var lease = new DirectoryLease();
        bool accepted = false;
        try
        {
            var walk = new DirectoryWalk(lease, expected, scope);
            SafeFileHandle last;
            walk.Resolve(requested, true, out last);
            if (walk.Root == null) return null;
            string path = PreviewEdit.ReadFinalPath(last, requested.Length + 5);
            if (!PreviewRequest.IsLocalPath(path)) return null;
            var targets = new List<PreviewEdit.Version>();
            foreach (string target in Components(path))
            {
                uint tag;
                SafeFileHandle pin;
                var version = Pin(lease, target, out tag, out pin);
                if (tag != 0) return null;
                targets.Add(version);
            }
            if (!targets[targets.Count - 1].SameIdentity(PreviewOverview.DirectoryIdentity(last))) return null;
            var identity = new DirectoryIdentity(requested, path, walk.Root, walk.Names.ToArray(),
                targets.ToArray(), walk.LinkCount, walk.Hops);
            if (expected != null && !expected.Matches(identity) || scope != null && !scope.Contains(identity))
                return null;
            lease.Identity = identity;
            accepted = true;
            return lease;
        }
        catch (IOException ex) { if (reportBusy && PreviewEdit.IsSharingViolation(ex)) throw; return null; }
        catch (UnauthorizedAccessException) { return null; }
        catch (ArgumentException) { return null; }
        catch (NotSupportedException) { return null; }
        finally { if (!accepted) lease.Dispose(); }
    }

    // Read only the two permitted link formats on the no-follow handle. Walk
    // substitute paths ourselves so an unsupported tag or UNC target is never
    // followed, even when hidden inside another directory link.
    private sealed class DirectoryWalk
    {
        internal readonly List<PreviewEdit.Version> Names = new List<PreviewEdit.Version>();
        internal readonly List<LinkHop> Hops = new List<LinkHop>();
        internal string Root;
        internal int LinkCount;
        private readonly DirectoryLease lease;
        private readonly DirectoryIdentity expected, scope;
        private byte[] reparse;

        internal DirectoryWalk(DirectoryLease lease, DirectoryIdentity expected, DirectoryIdentity scope)
        { this.lease = lease; this.expected = expected; this.scope = scope; }

        internal string Resolve(string requested, bool original, out SafeFileHandle last)
        {
            string parent = null;
            last = null;
            foreach (string component in Components(requested))
            {
                string path = parent == null ? component : Path.Combine(parent, Path.GetFileName(component));
                uint tag;
                var version = Pin(lease, path, out tag, out last);
                if (original) Names.Add(version);
                if (tag != 0)
                {
                    if (parent == null || Hops.Count >= 32 || (tag != JunctionTag && tag != SymlinkTag))
                        throw new IOException("Unsupported directory redirection.");
                    var hop = ReadHop(last, path, tag, version);
                    if (expected != null && !expected.AllowsLink(hop, Hops.Count) ||
                        scope != null && !scope.AllowsLink(hop, Hops.Count))
                        throw new IOException("Directory redirection has changed.");
                    Hops.Add(hop);
                    if (original) { Root = component; LinkCount = Names.Count; }
                    path = Resolve(LocalTarget(parent, hop), false, out last);
                }
                parent = path;
            }
            return parent;
        }

        private LinkHop ReadHop(SafeFileHandle handle, string path, uint tag, PreviewEdit.Version version)
        {
            if (reparse == null) reparse = new byte[16 * 1024];
            int used, start = tag == SymlinkTag ? 20 : 16;
            if (!DeviceIoControl(handle, GetReparsePoint, IntPtr.Zero, 0, reparse, reparse.Length, out used, IntPtr.Zero) ||
                used < start || used != 8 + BitConverter.ToUInt16(reparse, 4) || BitConverter.ToUInt32(reparse, 0) != tag)
                throw new IOException("Invalid directory redirection.");
            int offset = BitConverter.ToUInt16(reparse, 8), length = BitConverter.ToUInt16(reparse, 10);
            if (length == 0 || ((offset | length) & 1) != 0 || offset + length > used - start)
                throw new IOException("Invalid directory redirection name.");
            return new LinkHop { Path = path, Tag = tag, Version = version, Flags = tag == SymlinkTag ? BitConverter.ToUInt32(reparse, 16) : 0,
                Substitute = ReparseName.GetString(reparse, start + offset, length) };
        }

        private static string LocalTarget(string parent, LinkHop hop)
        {
            string path = hop.Substitute;
            if (path.IndexOf('\0') >= 0 || path.IndexOf('/') >= 0) throw new IOException("Invalid directory target.");
            if (hop.Flags == 1)
            {
                if (Path.IsPathRooted(path) || path.IndexOf(':') >= 0) throw new IOException("Expected a relative directory target.");
                path = Path.Combine(parent, path);
            }
            else
            {
                if (hop.Flags != 0 || !path.StartsWith(@"\??\", StringComparison.Ordinal))
                    throw new IOException("Expected a local directory target.");
                path = path.Substring(4);
                if (path.Length < 3 || path[1] != ':' || path[2] != '\\' || path.IndexOf(':', 2) >= 0)
                    throw new IOException("Expected a drive-letter directory target.");
            }
            path = Path.GetFullPath(path);
            if (path.Length > 3) path = path.TrimEnd('\\');
            if (!PreviewRequest.IsLocalPath(path)) throw new IOException("Expected a local directory target.");
            return path;
        }
    }

    private static Stack<string> Components(string path)
    {
        var entries = new Stack<string>();
        for (; path != null; path = Path.GetDirectoryName(path)) entries.Push(path);
        return entries;
    }

    private static PreviewEdit.Version Pin(DirectoryLease lease, string path, out uint tag, out SafeFileHandle handle)
    {
        handle = CreateFile(path, ReadAttributes, FileShare.Read, IntPtr.Zero, OpenExisting,
            NoFollow | NoRecall | BackupSemantics, IntPtr.Zero);
        int error = Marshal.GetLastWin32Error();
        lease.Pins.Push(handle);
        if (handle.IsInvalid) throw OpenError(error);
        AttributeTag info;
        if (!DirectoryHandle(handle, out info)) throw new IOException("FlashPeek source directory is unavailable.");
        tag = (info.Attributes & FileAttributes.ReparsePoint) == 0 ? 0 : info.Tag;
        if (tag == 0 && (info.Attributes & FileAttributes.ReparsePoint) != 0) throw new IOException();
        return PreviewOverview.DirectoryIdentity(handle);
    }

    private static bool DirectoryHandle(SafeFileHandle handle, out AttributeTag info)
    {
        info = default(AttributeTag);
        return !handle.IsInvalid && GetFileType(handle) == 1 &&
            GetFileInformationByHandleEx(handle, 9, out info, 8) && // FileAttributeTagInfo
            (info.Attributes & (FileAttributes.Directory | FileAttributes.Device | PreviewRequest.Cloud)) == FileAttributes.Directory;
    }

    private static FileStream OpenRead(string path)
    {
        return OpenLocal(path, FileAccess.Read, FileShare.Read);
    }

    internal static FileStream OpenLocal(string path, FileAccess access, FileShare share)
    {
        const uint GenericWrite = 0x40000000;
        var handle = CreateFile(path, GenericRead | (access == FileAccess.ReadWrite ? GenericWrite : 0), share,
            IntPtr.Zero, OpenExisting, NoFollow | NoRecall, IntPtr.Zero);
        try
        {
            if (handle.IsInvalid)
            {
                int error = Marshal.GetLastWin32Error();
                if (error == 2) throw new FileNotFoundException();
                if (error == 3) throw new DirectoryNotFoundException();
                if (error == 5) throw new UnauthorizedAccessException();
                throw OpenError(error);
            }
            if (GetFileType(handle) != 1) throw new IOException("Not a local disk file.");
            return new FileStream(handle, access);
        }
        catch { handle.Dispose(); throw; }
    }

    private static IOException OpenError(int error)
    {
        return new IOException("Local disk file is unavailable.", unchecked((int)0x80070000) | error);
    }

    public void Dispose()
    {
        if (Stream != null) Stream.Dispose();
        if (directory != null) directory.Dispose();
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct AttributeTag { internal FileAttributes Attributes; internal uint Tag; }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern SafeFileHandle CreateFile(string path, uint access, FileShare share, IntPtr security,
        uint disposition, uint flags, IntPtr template);

    [DllImport("kernel32.dll")]
    private static extern uint GetFileType(SafeFileHandle handle);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool GetFileInformationByHandleEx(SafeFileHandle handle, int kind, out AttributeTag info, uint size);

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool DeviceIoControl(SafeFileHandle handle, uint code, IntPtr input, int inputLength,
        [Out] byte[] output, int outputLength, out int bytesReturned, IntPtr overlapped);
}
