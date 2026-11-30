using System;
using System.Collections.Generic;
using System.IO;
using System.Runtime.InteropServices;
using Microsoft.Win32.SafeHandles;

// Read-only source lease. Never pass a redirected path to an edit session
// or to a decoder that reopens the file by name.
internal sealed class PreviewLinkedFile : IDisposable
{
    private const uint OpenExisting = 3, NoFollow = 0x00200000, NoRecall = 0x00100000;
    private const uint BackupSemantics = 0x02000000, ReadAttributes = 0x80, GenericRead = 0x80000000;
    private const uint JunctionTag = 0xA0000003, SymlinkTag = 0xA000000C;
    private readonly Stack<SafeFileHandle> pins = new Stack<SafeFileHandle>();
    internal FileStream Stream { get; private set; }
    internal string ResolvedPath { get; private set; }
    internal PreviewEdit.Version Version { get; private set; }

    private PreviewLinkedFile() { }

    internal static PreviewLinkedFile TryOpen(string requested)
    {
        var file = new PreviewLinkedFile();
        bool accepted = false;
        try
        {
            if (!file.PinParents(requested, true)) return null;
            file.Stream = OpenRead(requested);
            PreviewEdit.Version version;
            string path = PreviewEdit.ReadFinalPath(file.Stream, requested.Length + 5, out version);
            if (!PreviewRequest.IsLocalPath(path)) return null;

            // Hold the resolved parents for decoders that open by name. Verify
            // that name still designates the same file after acquiring the pins.
            file.PinParents(path, false);
            using (var resolved = OpenRead(path))
            {
                PreviewEdit.Version check;
                if (!PreviewEdit.IsLocalHandle(resolved, path, out check) || !version.Equals(check)) return null;
            }
            file.ResolvedPath = path;
            file.Version = version;
            accepted = true;
            return file;
        }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
        finally { if (!accepted) file.Dispose(); }
    }

    private bool PinParents(string path, bool allowLinks)
    {
        var parents = new Stack<string>();
        for (string parent = Path.GetDirectoryName(path); parent != null; parent = Path.GetDirectoryName(parent))
            parents.Push(parent);
        bool linked = false;
        foreach (string parent in parents)
        {
            var handle = CreateFile(parent, ReadAttributes, FileShare.Read, IntPtr.Zero,
                OpenExisting, NoFollow | NoRecall | BackupSemantics, IntPtr.Zero);
            pins.Push(handle);
            AttributeTag info;
            if (handle.IsInvalid || GetFileType(handle) != 1 || // FILE_TYPE_DISK
                !GetFileInformationByHandleEx(handle, 9, out info, 8) || // FileAttributeTagInfo
                (info.Attributes & (FileAttributes.Directory | FileAttributes.Device | PreviewRequest.Cloud)) != FileAttributes.Directory)
                throw new IOException("FlashPeek source directory is unavailable.");
            if ((info.Attributes & FileAttributes.ReparsePoint) == 0) continue;
            if (!allowLinks || (info.Tag != JunctionTag && info.Tag != SymlinkTag))
                throw new IOException("FlashPeek source directory has an unsupported redirection.");
            linked = true;
        }
        return linked;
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
                throw new IOException("Local disk file is unavailable.");
            }
            if (GetFileType(handle) != 1) throw new IOException("Not a local disk file.");
            return new FileStream(handle, access);
        }
        catch { handle.Dispose(); throw; }
    }

    public void Dispose()
    {
        if (Stream != null) Stream.Dispose();
        while (pins.Count != 0) pins.Pop().Dispose();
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
}
