using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Runtime.InteropServices;
using System.Text;
using Microsoft.Win32.SafeHandles;

internal static class PreviewOverview
{
    internal const int RowLimit = 500, CatalogEntryLimit = 50000;
    private const int CentralByteLimit = 8 * 1024 * 1024;
    private const long MaxBytes = 9007199254740991L;
    private const FileAttributes Skip = FileAttributes.ReparsePoint | FileAttributes.Device |
        FileAttributes.Offline | (FileAttributes)0x00440000;
    private static readonly Encoding ZipUtf8 = new UTF8Encoding(false, true);
    private static readonly Encoding ZipOem = Encoding.GetEncoding((int)GetOEMCP());
    private static readonly Encoding ZipGbk = Encoding.GetEncoding(936, EncoderFallback.ExceptionFallback, DecoderFallback.ExceptionFallback);

    internal static bool IsArchive(string ext)
    {
        return ext == "zip" || ext == "rar" || ext == "7z" || ext == "tar" || ext == "gz" || ext == "tgz" || ext == "bz2" || ext == "xz";
    }

    internal sealed class Row
    {
        public string name { get; set; }
        public bool directory { get; set; }
        public bool encrypted { get; set; }
        public long size { get; set; }
        public long packed { get; set; }
        public long modified { get; set; }
        public bool cloud { get; set; }
        public bool link { get; set; }
        public bool partial { get; set; }
        public bool extractable { get; set; }
        public bool? sizeKnown { get; set; }
        internal string Selector;
        // Byte ranges are server-only capabilities, never selectors from the UI.
        internal long StoredOffset = -1;
        internal uint? StoredCrc;
        internal Row Copy() { return (Row)MemberwiseClone(); }
    }

    internal sealed class Summary
    {
        public string kind { get; set; }
        public int files { get; set; }
        public int folders { get; set; }
        public int total { get { return files + folders; } }
        public long bytes { get; set; }
        public long packedBytes { get; set; }
        public double? compression { get { return (kind == "zip" || kind == "rar" && !truncated) && bytes > 0
            ? 1d - (double)packedBytes / bytes : (double?)null; } }
        public bool truncated { get; set; }
        public bool timedOut { get; set; }
        public bool listLimited { get; set; }
        public int skipped { get; set; }
        public List<Row> entries { get; private set; }
        internal int TopCount;
        internal bool ForwardPrefix;
        private readonly int archiveRows;

        internal Summary(string kind, int archiveRows = RowLimit)
        {
            this.kind = kind;
            this.archiveRows = archiveRows;
            entries = new List<Row>();
        }
        internal void Add(Row row)
        {
            if (row.directory) ++folders; else ++files;
            bytes = AddBytes(bytes, row.size);
            packedBytes = AddBytes(packedBytes, row.packed);
        }
        internal void AddArchive(Row row)
        {
            Add(row);
            if (entries.Count < archiveRows) entries.Add(row);
            listLimited = total > RowLimit;
        }
    }

    private static long AddBytes(long current, long value)
    {
        if (value < 0 || value > MaxBytes - current) throw new InvalidDataException("Preview size exceeds its numeric bound.");
        return current + value;
    }

    internal static Summary Folder(string source, string staging, Func<bool> current, Action<Row> continuation = null,
        int maxItems = 5000, int milliseconds = 400)
    {
        var time = Stopwatch.StartNew();
        var summary = new Summary("folder");
        var pending = new Queue<PendingFolder>();
        // Recursive totals only need one mutable accumulator per eligible
        // top-level directory, never a reference to every file in the listing.
        var children = new Dictionary<string, Row>(StringComparer.Ordinal);
        int visited = 0, budget = Math.Min(maxItems, 5000);
        using (PinParents(staging))
        using (Pin(staging))
        using (var index = new FolderIndex(staging, current))
        using (PinParents(source))
        using (Pin(source))
        {
            foreach (var item in new DirectoryInfo(source).EnumerateFileSystemInfos())
            {
                if (!current()) throw new TimeoutException();
                if (++visited == budget + 1) { pending.Clear(); children.Clear(); }
                var row = FolderRow(item, true);
                if (row == null) { summary.skipped++; continue; }
                index.Add(row);
                if (row.directory && !row.cloud && !row.link && visited <= budget)
                {
                    // Separate from the index record: adding its rolled-up
                    // size to the top-level total would count descendants twice.
                    var accumulator = new Row();
                    children.Add(row.name, accumulator);
                    pending.Enqueue(new PendingFolder(item.FullName, accumulator));
                }
            }
            summary.skipped = Math.Min(summary.skipped, 5000);
            bool skipRecursion = visited > budget;
            summary.truncated = skipRecursion;
            while (!summary.truncated && pending.Count != 0)
                Scan(pending.Dequeue(), pending, summary, time, current, budget, milliseconds, ref visited);
            foreach (var rest in pending) rest.Top.partial = true;
            foreach (var row in index.Sorted())
            {
                if ((summary.TopCount & 63) == 0 && !current()) throw new TimeoutException();
                if (summary.TopCount++ < 5000) summary.Add(row); // v1 statistic cap, not a listing cap
                if (row.directory)
                {
                    Row measured;
                    if (children.TryGetValue(row.name, out measured)) { row.size = measured.size; row.partial = measured.partial; }
                    else row.partial = true;
                }
                if (summary.entries.Count < RowLimit) summary.entries.Add(row);
                else if (continuation != null) continuation(row);
            }
            summary.listLimited = summary.TopCount > RowLimit;
        }
        return summary;
    }

    private sealed class PendingFolder
    {
        internal readonly string Path;
        internal readonly Row Top;
        internal PendingFolder(string path, Row top) { Path = path; Top = top; }
    }

    // Negotiated folder sessions publish a small enumeration prefix. Bound
    // candidates (including skipped devices), not just successfully added rows.
    internal const int FirstFolderCandidates = 32;
    internal static Summary FirstFolder(string source, Func<bool> current)
    {
        var result = new Summary("folder");
        using (var items = new DirectoryInfo(source).EnumerateFileSystemInfos().GetEnumerator())
            for (int i = 0; i < FirstFolderCandidates; ++i)
            {
                if (!current()) throw new TimeoutException();
                if (!items.MoveNext()) break;
                var row = FolderRow(items.Current, true);
                if (row == null) { ++result.skipped; continue; }
                if (row.directory) row.sizeKnown = false;
                result.Add(row);
                result.entries.Add(row);
            }
        result.truncated = true; // neither final order nor recursive totals are advertised
        return result;
    }

    internal static FolderIndex.Snapshot IndexFolder(string source, string staging, Func<bool> current, out int skipped)
    {
        skipped = 0;
        using (var index = new FolderIndex(staging, current))
        {
            foreach (var item in new DirectoryInfo(source).EnumerateFileSystemInfos())
            {
                if (!current()) throw new TimeoutException();
                var row = FolderRow(item, true);
                if (row == null) { if (skipped < 5000) ++skipped; continue; }
                index.Add(row);
            }
            return index.Freeze();
        }
    }

    internal static Summary FolderStats(string source, FolderIndex.Snapshot index, int skipped,
        Dictionary<string, Row> sizes, Func<bool> current)
    {
        const int limit = 5000;
        int visited = Math.Min(limit, index.Total + skipped);
        var clock = Stopwatch.StartNew();
        var result = new Summary("folder") { skipped = skipped, truncated = index.Total + skipped > limit,
            listLimited = index.Total > RowLimit };
        var pending = new Queue<PendingFolder>();
        for (int page = 1; page <= index.Pages && result.total < limit; ++page)
            foreach (var row in index.Page(page, current))
            {
                if (result.total >= limit) break;
                result.Add(row);
                if (!result.truncated && row.directory && !row.link && !row.cloud)
                {
                    var measured = new Row();
                    sizes.Add(row.name, measured);
                    pending.Enqueue(new PendingFolder(Path.Combine(source, row.name), measured));
                }
            }
        while (!result.truncated && pending.Count != 0)
            Scan(pending.Dequeue(), pending, result, clock, current, limit, 400, ref visited);
        foreach (var rest in pending) rest.Top.partial = true;
        result.skipped = Math.Min(limit, result.skipped);
        return result;
    }

    internal static PreviewEdit.Version DirectoryIdentity(SafeFileHandle pin)
    {
        PreviewEdit.Version version;
        if (!GetFileInformationByHandle(pin, out version)) throw new IOException("Directory identity unavailable.");
        return version;
    }

    private static Row FolderRow(FileSystemInfo item, bool top)
    {
        var attributes = item.Attributes;
        bool cloud = (attributes & PreviewRequest.Cloud) != 0;
        bool link = !cloud && (attributes & FileAttributes.ReparsePoint) != 0;
        if ((attributes & FileAttributes.Device) != 0 || !top && link) return null;
        var file = item as FileInfo;
        return new Row { name = item.Name, directory = file == null, cloud = cloud, link = link,
            size = file == null || link ? 0 : file.Length, modified = (item.LastWriteTimeUtc.Ticks - 621355968000000000L) / 10000 };
    }

    private static void Scan(PendingFolder path, Queue<PendingFolder> pending, Summary result, Stopwatch time, Func<bool> current,
        int maxItems, int milliseconds, ref int visited)
    {
        try
        {
            if (!FolderBudget(result, time, current, maxItems, milliseconds, visited)) { path.Top.partial = true; return; }
            using (PinParents(path.Path))
            using (Pin(path.Path))
            foreach (var item in new DirectoryInfo(path.Path).EnumerateFileSystemInfos())
            {
                if (!FolderBudget(result, time, current, maxItems, milliseconds, visited)) { path.Top.partial = true; return; }
                ++visited;
                var row = FolderRow(item, false);
                if (row == null) { ++result.skipped; path.Top.partial = true; continue; }
                result.Add(row);
                path.Top.size = AddBytes(path.Top.size, row.size);
                if (row.directory)
                {
                    if (row.cloud) path.Top.partial = true;
                    else pending.Enqueue(new PendingFolder(item.FullName, path.Top));
                }
            }
        }
        catch (IOException) { ++result.skipped; path.Top.partial = true; }
        catch (UnauthorizedAccessException) { ++result.skipped; path.Top.partial = true; }
    }

    private static bool FolderBudget(Summary result, Stopwatch time, Func<bool> current, int items, int milliseconds, int visited)
    {
        if (!current()) throw new TimeoutException();
        if (visited < items && time.ElapsedMilliseconds < milliseconds) return true;
        result.truncated = true;
        result.timedOut = time.ElapsedMilliseconds >= milliseconds;
        return false;
    }

    internal sealed class DirectoryPins : IDisposable
    {
        internal readonly Stack<SafeFileHandle> Handles = new Stack<SafeFileHandle>();
        public void Dispose() { while (Handles.Count != 0) Handles.Pop().Dispose(); }
    }

    internal static DirectoryPins PinParents(string path)
    {
        var pins = new DirectoryPins();
        var parents = new Stack<string>();
        for (string parent = Path.GetDirectoryName(path); parent != null; parent = Path.GetDirectoryName(parent))
            parents.Push(parent);
        try
        {
            foreach (string parent in parents) pins.Handles.Push(Pin(parent));
            return pins;
        }
        catch { pins.Dispose(); throw; }
    }

    // Open the directory itself and keep ancestors pinned without write/delete share.
    // Enumeration never descends through links, including one swapped in after enumeration.
    internal static SafeFileHandle Pin(string path)
    {
        var handle = CreateFile(path, 0x80, 1, IntPtr.Zero, 3, 0x02300000, IntPtr.Zero);
        PreviewEdit.Version info;
        if (!handle.IsInvalid && GetFileInformationByHandle(handle, out info) &&
            (info.Attributes & (Skip | FileAttributes.Directory)) == FileAttributes.Directory) return handle;
        handle.Dispose();
        throw new IOException("Directory is not available for local enumeration.");
    }

    internal static Summary Zip(FileStream source, Func<bool> current, int archiveRows = RowLimit)
    {
        var result = new Summary("zip", archiveRows);
        var watch = Stopwatch.StartNew();
        Func<bool> withinBudget = () => current() && watch.ElapsedMilliseconds < 2000;
        // Framework ZipArchive exposes sizes and decoded names, but not encryption bits.
        // Bound and verify the central directory before allowing its eager enumeration.
        var names = new List<string>();
        var flags = CentralDirectory(source, withinBudget, names: names);
        source.Position = 0;
        using (var zip = new ZipArchive(source, ZipArchiveMode.Read, true, ZipOem))
        {
            if (zip.Entries.Count != flags.Count) throw new InvalidDataException();
            for (int i = 0; i < zip.Entries.Count; ++i)
            {
                if (!withinBudget()) throw new TimeoutException();
                var entry = zip.Entries[i];
                var name = names[i];
                var row = new Row { name = DisplayName(name), directory = name.EndsWith("/", StringComparison.Ordinal) ||
                    name.EndsWith("\\", StringComparison.Ordinal) || (flags[i] & 2) != 0,
                    encrypted = (flags[i] & 1) != 0, size = entry.Length, packed = entry.CompressedLength,
                    modified = (entry.LastWriteTime.ToUniversalTime().Ticks - 621355968000000000L) / 10000 };
                if (!row.directory && (flags[i] & 5) == 0 && row.size <= PreviewRequest.ArchiveEntryLimit &&
                    row.packed <= PreviewRequest.ArchiveEntryLimit && PreviewRequest.SafeEntryName(name))
                {
                    row.extractable = true;
                    row.Selector = name;
                }
                result.AddArchive(row);
            }
        }
        return result;
    }

    internal static string DisplayName(string name)
    {
        int length = Math.Min(name.Length, 255);
        if (length < name.Length && Char.IsHighSurrogate(name[length - 1])) --length;
        var chars = name.Substring(0, length).ToCharArray();
        for (int i = 0; i < chars.Length; ++i)
            if (Char.IsControl(chars[i]) || Char.GetUnicodeCategory(chars[i]) == System.Globalization.UnicodeCategory.Format ||
                (Char.IsHighSurrogate(chars[i]) && (i + 1 == chars.Length || !Char.IsLowSurrogate(chars[i + 1]))) ||
                (Char.IsLowSurrogate(chars[i]) && (i == 0 || !Char.IsHighSurrogate(chars[i - 1]))))
                chars[i] = '\uFFFD';
        return new string(chars) + (length < name.Length ? "…" : "");
    }

    private static string ZipName(byte[] name, bool utf8)
    {
        if (utf8) return ZipUtf8.GetString(name);
        if (ZipOem.CodePage != 936 && ZipOem.CodePage != 950)
        {
            try
            {
                var chinese = ZipGbk.GetString(name);
                int han = 0;
                foreach (char c in chinese) if (c >= '\u3400' && c <= '\u9fff') han++;
                if (han >= 2 || han == 1 && name.Length == chinese.Length + 1) return chinese;
            }
            catch (DecoderFallbackException) { }
        }
        return ZipOem.GetString(name);
    }

    internal static List<byte> CentralDirectory(Stream source, Func<bool> current, List<uint> checksums = null,
        List<string> names = null)
    {
        int tailSize = (int)Math.Min(source.Length, 65535 + 22);
        if (tailSize < 22) throw new InvalidDataException();
        var tail = new byte[tailSize];
        long tailStart = source.Length - tailSize;
        source.Position = tailStart;
        if (PreviewRequest.Read(source, tail) != tailSize) throw new InvalidDataException();
        int eocd = tail.Length - 22;
        while (eocd >= 0 && U32(tail, eocd) != 0x06054b50) --eocd;
        if (eocd < 0 || eocd + 22 + U16(tail, eocd + 20) != tail.Length ||
            U16(tail, eocd + 4) != 0 || U16(tail, eocd + 6) != 0 ||
            U16(tail, eocd + 8) != U16(tail, eocd + 10)) throw new InvalidDataException();
        for (int i = eocd + 1; i <= tail.Length - 4; ++i)
            if (U32(tail, i) == 0x06054b50) throw new InvalidDataException(); // An ambiguous backwards EOCD search.
        ulong count = U16(tail, eocd + 10), size = U32(tail, eocd + 12), offset = U32(tail, eocd + 16);
        ulong boundary = (ulong)(tailStart + eocd);
        var header = new byte[56];
        if (count == 65535 || size == UInt32.MaxValue || offset == UInt32.MaxValue)
        {
            if (boundary < 20) throw new InvalidDataException();
            source.Position = (long)boundary - 20;
            if (PreviewRequest.Read(source, header, 20) != 20 || U32(header, 0) != 0x07064b50 ||
                U32(header, 4) != 0 || U32(header, 16) != 1) throw new InvalidDataException();
            ulong record = U64(header, 8);
            if (boundary < 76 || record != boundary - 76) throw new InvalidDataException();
            source.Position = (long)record;
            if (PreviewRequest.Read(source, header) != header.Length || U32(header, 0) != 0x06064b50 ||
                U64(header, 4) != boundary - 32 - record || U32(header, 16) != 0 || U32(header, 20) != 0 ||
                U64(header, 24) != U64(header, 32)) throw new InvalidDataException();
            ulong longCount = U64(header, 32), longSize = U64(header, 40), longOffset = U64(header, 48);
            if ((count != 65535 && count != longCount) || (size != UInt32.MaxValue && size != longSize) ||
                (offset != UInt32.MaxValue && offset != longOffset)) throw new InvalidDataException();
            count = longCount; size = longSize; offset = longOffset; boundary = record;
        }
        if (size > CentralByteLimit || count > CatalogEntryLimit) throw new NotSupportedException("ZIP catalog exceeds the preview budget.");
        if (offset > boundary || size != boundary - offset) throw new InvalidDataException();
        long end = (long)(offset + size);
        source.Position = (long)offset;
        var flags = new List<byte>((int)count);
        while (source.Position < end)
        {
            if (!current()) throw new TimeoutException();
            if ((ulong)flags.Count >= count || end - source.Position < 46 || PreviewRequest.Read(source, header, 46) != 46 ||
                U32(header, 0) != 0x02014b50 || U16(header, 34) != 0) throw new InvalidDataException();
            int nameLength = U16(header, 28);
            int skip = nameLength + U16(header, 30) + U16(header, 32);
            if (nameLength == 0 || skip > end - source.Position) throw new InvalidDataException();
            if (names != null)
            {
                var name = new byte[nameLength];
                if (PreviewRequest.Read(source, name) != nameLength) throw new InvalidDataException();
                names.Add(ZipName(name, (U16(header, 8) & 0x800) != 0));
                skip -= nameLength;
            }
            source.Position += skip;
            uint attributes = U32(header, 38);
            bool dir = (attributes & 0x10) != 0 || (attributes >> 28) == 4;
            var mode = attributes >> 28;
            flags.Add((byte)(((U16(header, 8) & 0x41) != 0 ? 1 : 0) | (dir ? 2 : 0) |
                (mode != 0 && mode != 8 ? 4 : 0)));
            if (checksums != null) checksums.Add(U32(header, 16));
        }
        if ((ulong)flags.Count != count) throw new InvalidDataException();
        return flags;
    }

    private static ushort U16(byte[] bytes, int offset) { return BitConverter.ToUInt16(bytes, offset); }
    private static uint U32(byte[] bytes, int offset) { return BitConverter.ToUInt32(bytes, offset); }
    private static ulong U64(byte[] bytes, int offset) { return BitConverter.ToUInt64(bytes, offset); }

    private static class Crc32
    {
        internal static readonly uint[] Table = MakeTable();

        private static uint[] MakeTable()
        {
            var table = new uint[256];
            for (uint n = 0; n < table.Length; n++)
            {
                uint value = n;
                for (int k = 0; k < 8; k++) value = (value >> 1) ^ ((value & 1) != 0 ? 0xedb88320U : 0);
                table[n] = value;
            }
            return table;
        }
    }

    internal static uint UpdateCrc(uint crc, byte[] bytes, int start, int count)
    {
        var table = Crc32.Table;
        for (int i = start, end = start + count; i < end; i++) crc = table[(crc ^ bytes[i]) & 255] ^ (crc >> 8);
        return crc;
    }

    internal static uint Crc(byte[] bytes, int start, int count) { return ~UpdateCrc(UInt32.MaxValue, bytes, start, count); }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern SafeFileHandle CreateFile(string path, uint access, uint share, IntPtr security,
        uint creation, uint flags, IntPtr template);
    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool GetFileInformationByHandle(SafeFileHandle handle, out PreviewEdit.Version version);
    [DllImport("kernel32.dll")]
    private static extern uint GetOEMCP();
}
