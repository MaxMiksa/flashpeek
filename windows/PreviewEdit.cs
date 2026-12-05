using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Security.AccessControl;
using System.Text;
using Microsoft.Win32.SafeHandles;

internal sealed class PreviewEdit
{
    internal const int TextLimit = 160 * 1024;
    internal const int LineLimit = 4000, ColumnLimit = 8192;
    private const string AutoExtensions = " txt text md markdown rst adoc org log csv tsv json jsonc yaml yml toml ini ";
    private const string AutoNames = " readme license .gitignore .gitattributes .env.example ";
    private const string ManualExtensions = " js ts py sh ps1 tsx jsx html css scss less xml sql rs go java cs cpp c h hpp bat cmd vue svelte ";
    private const string ManualNames = " dockerfile makefile ";
    private const FileShare Shared = FileShare.ReadWrite | FileShare.Delete;
    private static readonly UTF8Encoding Utf8 = new UTF8Encoding(false, true);
    private readonly string path;
    private readonly bool bom, crlf;
    private Version version;
    private byte[] original;
    internal Version SnapshotVersion { get { return version; } }

    private PreviewEdit(string path, Version version, byte[] bytes, bool bom, bool crlf)
    {
        this.path = path;
        this.version = version;
        original = bytes;
        this.bom = bom;
        this.crlf = crlf;
    }

    private static bool Listed(string list, string word)
    {
        return word.Length > 0 && word.IndexOf(' ') < 0 && list.Contains(" " + word + " ");
    }

    internal static string Mode(string name, string extension)
    {
        name = name.ToLowerInvariant();
        if (name == ".env" || (name.StartsWith(".env.", StringComparison.Ordinal) && name != ".env.example"))
            return null;
        if (Listed(AutoExtensions, extension) || Listed(AutoNames, name)) return "auto";
        if (Listed(ManualExtensions, extension) || Listed(ManualNames, name)) return "manual";
        return null;
    }

    internal static FileStream OpenText(string path, bool editable, out bool writable)
    {
        if (editable)
        {
            // Capture a stable snapshot on the same handle that proves data-write access.
            try
            {
                var stream = PreviewLinkedFile.OpenLocal(path, FileAccess.ReadWrite, FileShare.Read | FileShare.Delete);
                writable = true;
                return stream;
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
        writable = false;
        return PreviewLinkedFile.OpenLocal(path, FileAccess.Read, Shared);
    }

    internal static bool IsSharingViolation(IOException error)
    {
        return error.HResult == unchecked((int)0x80070020) || error.HResult == unchecked((int)0x80070021);
    }

    internal static PreviewEdit TryCreate(string path, Version version, byte[] bytes, bool bom, bool crlf)
    {
        if (version.Links != 1 || (version.Attributes & FileAttributes.ReadOnly) != 0 ||
            ((ulong)version.SizeHigh << 32 | version.SizeLow) != (ulong)bytes.Length) return null;
        return new PreviewEdit(path, version, bytes, bom, crlf);
    }

    internal string Save(string body)
    {
        if (body.Length > TextLimit) return "limit";
        int lines = 1, column = 0;
        foreach (char ch in body)
        {
            if (ch == '\n') { if (++lines > LineLimit) return "limit"; column = 0; }
            else if (Char.IsControl(ch) && ch != '\t' || ch == '\uFFFE' || ch == '\uFFFF' || ++column > ColumnLimit) return "limit";
        }

        byte[] bytes;
        try { bytes = Utf8.GetBytes((bom ? "\uFEFF" : "") + (crlf ? body.Replace("\n", "\r\n") : body)); }
        catch (EncoderFallbackException) { return "limit"; }
        if (bytes.Length > TextLimit) return "limit";

        PreviewOverview.DirectoryPins pins;
        try { pins = PreviewOverview.PinParents(path); }
        catch (IOException) { return "conflict"; }
        catch (UnauthorizedAccessException) { return "error"; }
        try
        {
            // Deny data writers while comparing and replacing. Share Delete so ReplaceFile can operate.
            using (pins)
            using (var existing = PreviewLinkedFile.OpenLocal(path, FileAccess.Read, FileShare.Read | FileShare.Delete))
            {
                Version current;
                if (!TryVersion(existing, path, out current) || !version.Equals(current) ||
                    !Contains(existing, original)) return "conflict";
                if (Same(bytes, original)) return "saved";

                var access = existing.GetAccessControl();
                string temporary = Path.Combine(Path.GetDirectoryName(path), ".preview-" + Guid.NewGuid().ToString("N") + ".tmp");
                try
                {
                    // Apply the source's access rules as the temporary file is created, before writing any content.
                    using (var output = new FileStream(temporary, FileMode.CreateNew, FileSystemRights.Write,
                        FileShare.None, 4096, FileOptions.None, access))
                    {
                        output.Write(bytes, 0, bytes.Length);
                        output.Flush(true);
                    }
                    using (var latest = PreviewLinkedFile.OpenLocal(path, FileAccess.Read, FileShare.Read | FileShare.Delete))
                        if (!TryVersion(latest, path, out current) || !version.Equals(current) ||
                            !Contains(latest, original)) return "conflict";
                    Replace(temporary);
                }
                finally { TryDelete(temporary); }
            }
        }
        catch (FileNotFoundException) { return "conflict"; }
        catch (DirectoryNotFoundException) { return "conflict"; }
        catch (IOException) { return "error"; }
        catch (UnauthorizedAccessException) { return "error"; }

        // The write succeeded. If an external writer now wins the race, don't adopt its version.
        try
        {
            using (var replacement = PreviewLinkedFile.OpenLocal(path, FileAccess.Read, Shared))
            {
                Version current;
                if (TryVersion(replacement, path, out current) && Contains(replacement, bytes))
                {
                    version = current;
                    original = bytes;
                }
            }
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        return "saved";
    }

    private void Replace(string temporary)
    {
        // Keep the original's name recoverable if ReplaceFile removes it but cannot move the replacement.
        string recovery = temporary + ".original";
        try { File.Replace(temporary, path, recovery); }
        catch (IOException)
        {
            if (!File.Exists(path) && File.Exists(recovery))
            {
                try { File.Move(recovery, path); } // Never overwrite a file created meanwhile.
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
            }
            throw;
        }
        TryDelete(recovery);
    }

    private static void TryDelete(string path)
    {
        try { File.Delete(path); }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }

    private static bool Contains(FileStream stream, byte[] expected)
    {
        if (stream.Length != expected.Length) return false;
        var actual = new byte[expected.Length];
        return PreviewRequest.Read(stream, actual) == actual.Length && stream.Length == expected.Length && Same(actual, expected);
    }

    private static bool Same(byte[] actual, byte[] expected)
    {
        if (actual.Length != expected.Length) return false;
        for (int i = 0; i < actual.Length; i++) if (actual[i] != expected[i]) return false;
        return true;
    }

    private static bool TryVersion(FileStream stream, string path, out Version version)
    {
        var handle = stream.SafeFileHandle;
        return GetFileInformationByHandle(handle, out version) && version.Links == 1 &&
            (version.Attributes & (FileAttributes.ReadOnly | FileAttributes.ReparsePoint | FileAttributes.Directory |
                FileAttributes.Offline | (FileAttributes)0x00440000)) == 0 &&
            MatchesPath(handle, path) && !IsRedirected(path);
    }

    internal static bool IsLocalHandle(FileStream stream, string path, out Version version)
    {
        var handle = stream.SafeFileHandle;
        return IsOrdinaryFile(handle, out version) && MatchesPath(handle, path);
    }

    private static bool IsOrdinaryFile(SafeFileHandle handle, out Version version)
    {
        return GetFileInformationByHandle(handle, out version) &&
            (version.Attributes & (FileAttributes.ReparsePoint | FileAttributes.Directory | FileAttributes.Device |
                PreviewRequest.Cloud)) == 0;
    }

    private static bool MatchesPath(SafeFileHandle handle, string path)
    {
        var final = new StringBuilder(path.Length + 5);
        return GetFinalPathNameByHandle(handle, final, (uint)final.Capacity, 0) == path.Length + 4 &&
            String.Equals(final.ToString(), @"\\?\" + path, StringComparison.OrdinalIgnoreCase);
    }

    internal static string ReadFinalPath(FileStream stream, int capacity, out Version version)
    {
        var handle = stream.SafeFileHandle;
        return IsOrdinaryFile(handle, out version) ? ReadFinalPath(handle, capacity) : null;
    }

    internal static string ReadFinalPath(SafeFileHandle handle, int capacity)
    {
        var final = new StringBuilder(capacity);
        uint length = GetFinalPathNameByHandle(handle, final, (uint)final.Capacity, 0);
        if (length >= final.Capacity && length <= 32768)
        {
            final.EnsureCapacity((int)length);
            length = GetFinalPathNameByHandle(handle, final, (uint)final.Capacity, 0);
        }
        return length > 4 && length < final.Capacity && final.ToString(0, 4) == @"\\?\"
            ? final.ToString(4, (int)length - 4) : null;
    }

    internal static bool IsRedirected(string path)
    {
        for (string entry = path; entry != null; entry = Path.GetDirectoryName(entry))
            if ((File.GetAttributes(entry) & FileAttributes.ReparsePoint) != 0) return true;
        return false;
    }

    [StructLayout(LayoutKind.Sequential)]
    internal struct Version
    {
        internal FileAttributes Attributes;
        internal uint CreatedLow, CreatedHigh, AccessLow, AccessHigh, WriteLow, WriteHigh;
        internal uint Volume, SizeHigh, SizeLow, Links, IndexHigh, IndexLow;
        internal long Length { get { return ((long)SizeHigh << 32) | SizeLow; } }

        internal bool SameIdentity(Version other)
        {
            return Volume == other.Volume && IndexHigh == other.IndexHigh && IndexLow == other.IndexLow &&
                CreatedHigh == other.CreatedHigh && CreatedLow == other.CreatedLow;
        }

        internal bool Equals(Version other)
        {
            return Attributes == other.Attributes && CreatedLow == other.CreatedLow && CreatedHigh == other.CreatedHigh &&
                WriteLow == other.WriteLow && WriteHigh == other.WriteHigh && Volume == other.Volume &&
                SizeHigh == other.SizeHigh && SizeLow == other.SizeLow && Links == other.Links &&
                IndexHigh == other.IndexHigh && IndexLow == other.IndexLow;
        }
    }

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool GetFileInformationByHandle(SafeFileHandle handle, out Version version);

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern uint GetFinalPathNameByHandle(SafeFileHandle handle, StringBuilder path, uint length, uint flags);
}
