using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

// Request-local external merge sort for a flat Windows directory. The directory
// is pinned by the caller; runs are exclusive, create-new and delete-on-close.
internal sealed class FolderIndex : IDisposable
{
    internal const int BatchRows = 1024;
    internal const long ByteBudget = 128L * 1024 * 1024;
    private readonly List<PreviewOverview.Row> batch = new List<PreviewOverview.Row>();
    private readonly List<FileStream> levels = new List<FileStream>();
    private readonly string directory;
    private readonly Func<bool> current;
    private long bytes;

    internal FolderIndex(string directory, Func<bool> current) { this.directory = directory; this.current = current; }
    internal sealed class Limit : IOException { }
    private void Check() { if (!current()) throw new TimeoutException(); }

    internal void Add(PreviewOverview.Row row)
    {
        // 19 fixed bytes plus the exact UTF-16 name. During compaction both
        // inputs and output can coexist, so disk use stays below 2 * ByteBudget.
        bytes += 19 + 2 * row.name.Length;
        if (bytes > ByteBudget) throw new Limit();
        if (batch.Count == BatchRows) Spill();
        batch.Add(row);
    }

    private static int Compare(PreviewOverview.Row a, PreviewOverview.Row b)
    {
        if (a.directory != b.directory) return a.directory ? -1 : 1;
        int byName = StringComparer.OrdinalIgnoreCase.Compare(a.name, b.name);
        return byName != 0 ? byName : StringComparer.Ordinal.Compare(a.name, b.name);
    }

    private FileStream Run()
    {
        return new FileStream(Path.Combine(directory, "index-" + Guid.NewGuid().ToString("N") + ".tmp"),
            FileMode.CreateNew, FileAccess.ReadWrite, FileShare.None, 16384, FileOptions.DeleteOnClose | FileOptions.SequentialScan);
    }

    private void Write(FileStream output, IEnumerable<PreviewOverview.Row> rows)
    {
        using (var writer = new BinaryWriter(output, Encoding.UTF8, true))
        {
            int n = 0;
            foreach (var row in rows)
            {
                if ((n++ & 127) == 0) Check();
                WriteRow(writer, row);
            }
        }
        output.Position = 0;
    }

    private static void WriteRow(BinaryWriter writer, PreviewOverview.Row row)
    {
        writer.Write(checked((ushort)row.name.Length));
        foreach (char c in row.name) writer.Write((ushort)c);
        writer.Write((byte)((row.directory ? 1 : 0) | (row.cloud ? 2 : 0) | (row.link ? 4 : 0)));
        writer.Write(row.size);
        writer.Write(row.modified);
    }

    private static PreviewOverview.Row ReadRow(BinaryReader reader)
    {
        var name = new char[reader.ReadUInt16()];
        for (int i = 0; i < name.Length; ++i) name[i] = (char)reader.ReadUInt16();
        byte flags = reader.ReadByte();
        return new PreviewOverview.Row { name = new string(name), directory = (flags & 1) != 0,
            cloud = (flags & 2) != 0, link = (flags & 4) != 0, size = reader.ReadInt64(), modified = reader.ReadInt64() };
    }

    private static IEnumerable<PreviewOverview.Row> Read(FileStream stream)
    {
        long end = stream.Length;
        using (var reader = new BinaryReader(stream, Encoding.UTF8, true))
            while (stream.Position < end)
                yield return ReadRow(reader);
    }

    private static IEnumerable<PreviewOverview.Row> Merge(IEnumerable<PreviewOverview.Row> a, IEnumerable<PreviewOverview.Row> b)
    {
        using (var x = a.GetEnumerator())
        using (var y = b.GetEnumerator())
        {
            bool left = x.MoveNext(), right = y.MoveNext();
            while (left || right)
            {
                if (!right || left && Compare(x.Current, y.Current) <= 0) { yield return x.Current; left = x.MoveNext(); }
                else { yield return y.Current; right = y.MoveNext(); }
            }
        }
    }

    private void Spill()
    {
        Check();
        batch.Sort(Compare);
        FileStream run = Run();
        try
        {
            Write(run, batch);
            batch.Clear();
            // One run per power of two: never open an unbounded number of files.
            int level = 0;
            while (level < levels.Count && levels[level] != null)
            {
                var combined = Run();
                try { Write(combined, Merge(Read(levels[level]), Read(run))); }
                catch { combined.Dispose(); throw; }
                levels[level].Dispose();
                levels[level++] = null;
                run.Dispose();
                run = combined;
            }
            if (level == levels.Count) levels.Add(run); else levels[level] = run;
            run = null;
        }
        finally { if (run != null) run.Dispose(); }
    }

    internal IEnumerable<PreviewOverview.Row> Sorted()
    {
        Check();
        batch.Sort(Compare);
        IEnumerable<PreviewOverview.Row> rows = batch;
        foreach (var stream in levels) if (stream != null) rows = Merge(rows, Read(stream));
        return rows;
    }

    // One compact, seekable lease, not a directory full of serialized UI pages.
    // Small indexes stay in the bounded sort batch. Large ones retain only
    // offsets in memory and materialize at most one requested page at a time.
    internal sealed class Snapshot : IDisposable
    {
        internal List<PreviewOverview.Row> Small;
        internal FileStream Stream;
        internal readonly List<long> Offsets = new List<long>();
        internal int Total;
        internal int Pages { get { return (Total + PreviewOverview.RowLimit - 1) / PreviewOverview.RowLimit; } }

        internal List<PreviewOverview.Row> Page(int page, Func<bool> current)
        {
            if (page < 1 || page > Pages) throw new ArgumentOutOfRangeException("page");
            int start = (page - 1) * PreviewOverview.RowLimit, n = Math.Min(PreviewOverview.RowLimit, Total - start);
            if (!current()) throw new TimeoutException();
            if (Small != null) return Small.GetRange(start, n);
            var rows = new List<PreviewOverview.Row>(n);
            Stream.Position = Offsets[page - 1];
            using (var reader = new BinaryReader(Stream, Encoding.UTF8, true))
                for (int i = 0; i < n; ++i)
                {
                    if ((i & 31) == 0 && !current()) throw new TimeoutException();
                    rows.Add(ReadRow(reader));
                }
            return rows;
        }

        public void Dispose() { if (Stream != null) Stream.Dispose(); Small = null; Offsets.Clear(); }
    }

    internal Snapshot Freeze()
    {
        var snapshot = new Snapshot();
        try
        {
            var sorted = Sorted();
            if (levels.Count == 0) { snapshot.Small = batch; snapshot.Total = batch.Count; }
            else
            {
                snapshot.Stream = Run();
                using (var writer = new BinaryWriter(snapshot.Stream, Encoding.UTF8, true))
                    foreach (var row in sorted)
                    {
                        if ((snapshot.Total & 63) == 0) Check();
                        if (snapshot.Total++ % PreviewOverview.RowLimit == 0) snapshot.Offsets.Add(snapshot.Stream.Position);
                        WriteRow(writer, row);
                    }
            }
            Check();
            return snapshot;
        }
        catch { snapshot.Dispose(); throw; }
    }

    public void Dispose() { foreach (var stream in levels) if (stream != null) stream.Dispose(); }
}
