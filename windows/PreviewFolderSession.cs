using System;
using System.Collections.Generic;
using System.IO;
using System.Threading;

// The request owns its lease. No global source-path cache, and no paths or
// row selectors supplied by the runner ever reach filesystem APIs.
internal sealed partial class PreviewRequest
{
    private FolderLease folderLease;
    private int folderReleased;

    internal void StageSessionFolder(string source, Dictionary<string, object> data, Func<bool> current)
    {
        if (source != Original || !IsLocalPath(source)) throw new IOException("Invalid folder source.");
        using (PreviewOverview.PinParents(directory))
        using (var staging = PreviewOverview.Pin(directory))
        using (PreviewOverview.PinParents(source))
        using (var pin = PreviewOverview.Pin(source))
        {
            var first = PreviewOverview.FirstFolder(source, current);
            var lease = new FolderLease(PreviewOverview.DirectoryIdentity(pin), PreviewOverview.DirectoryIdentity(staging), first.entries);
            if (Interlocked.CompareExchange(ref folderLease, lease, null) != null)
                throw new InvalidOperationException("Folder already prepared.");
            if (!current() || Thread.VolatileRead(ref folderReleased) != 0)
            {
                ReleaseSessionFolder();
                throw new TimeoutException();
            }
            data["overview"] = first;
        }
    }

    internal object RequestFolderPart(string operation, int index, Func<bool> current)
    { return RequestFolderPart(Original, directory, operation, index, current); }

    internal object RequestFolderPart(string source, string requestDirectory, string operation, int index, Func<bool> current)
    {
        var lease = Interlocked.CompareExchange(ref folderLease, null, null);
        if (lease == null || source != Original || requestDirectory != directory)
            throw new InvalidOperationException("No matching folder session.");
        if (operation == "folder-page" ? index <= 0 :
            (operation != "folder-index" && operation != "folder-stats") || index != 0)
            throw new InvalidDataException("Invalid folder part.");
        return lease.Request(source, directory, operation, index, current);
    }

    internal void ReleaseSessionFolder()
    {
        Interlocked.Exchange(ref folderReleased, 1);
        var lease = Interlocked.Exchange(ref folderLease, null);
        if (lease != null) lease.Dispose();
    }

    private sealed class FolderLease : IDisposable
    {
        private readonly PreviewEdit.Version identity, stagingIdentity;
        private readonly object gate = new object();
        private volatile bool closed;
        private FolderIndex.Snapshot snapshot;
        private int skipped;
        private PreviewOverview.Summary stats;
        private Dictionary<string, PreviewOverview.Row> sizes;

        private readonly List<PreviewOverview.Row> prefix;
        internal FolderLease(PreviewEdit.Version source, PreviewEdit.Version staging, List<PreviewOverview.Row> first)
        { identity = source; stagingIdentity = staging; prefix = first; }

        internal bool MatchesRow(PreviewEdit.Version folder, int index, string name, Func<bool> current)
        {
            if (index < 0 || !Same(identity, folder) || closed) return false;
            if (index < prefix.Count && Selectable(prefix[index], name)) return true;
            lock (gate)
            {
                if (snapshot == null || index >= snapshot.Total || closed || !current()) return false;
                var page = snapshot.Page(index / PreviewOverview.RowLimit + 1, current);
                return Selectable(page[index % PreviewOverview.RowLimit], name);
            }
        }

        private static bool Selectable(PreviewOverview.Row row, string name)
        { return !row.link && !row.cloud && row.name == name; }

        private static bool Same(PreviewEdit.Version a, PreviewEdit.Version b)
        {
            return a.Volume == b.Volume && a.IndexHigh == b.IndexHigh && a.IndexLow == b.IndexLow &&
                a.CreatedHigh == b.CreatedHigh && a.CreatedLow == b.CreatedLow;
        }

        internal object Request(string source, string staging, string operation, int index, Func<bool> current)
        {
            Func<bool> active = () => !closed && current();
            while (!Monitor.TryEnter(gate, 15))
                if (!active()) throw new TimeoutException();
            try
            {
                if (!active()) throw new TimeoutException();
                using (PreviewOverview.PinParents(staging))
                using (var output = PreviewOverview.Pin(staging))
                using (PreviewOverview.PinParents(source))
                using (var input = PreviewOverview.Pin(source))
                {
                    var before = PreviewOverview.DirectoryIdentity(input);
                    if (!Same(identity, before) ||
                        !Same(stagingIdentity, PreviewOverview.DirectoryIdentity(output)))
                        throw new IOException("Folder replaced since prepare.");
                    if (snapshot == null)
                    {
                        var built = PreviewOverview.IndexFolder(source, staging, active, out skipped);
                        try
                        {
                            // Enumeration is not atomic on Windows. If the directory
                            // changed while building, never present a torn list as final.
                            var after = PreviewOverview.DirectoryIdentity(input);
                            if (before.WriteHigh != after.WriteHigh || before.WriteLow != after.WriteLow)
                                throw new IOException("Folder changed during indexing; retry.");
                            if (!active()) throw new TimeoutException();
                            snapshot = built;
                        }
                        finally { if (snapshot != built) built.Dispose(); }
                    }
                    object part;
                    if (operation == "folder-stats")
                    {
                        if (stats == null)
                        {
                            var measured = new Dictionary<string, PreviewOverview.Row>(StringComparer.Ordinal);
                            stats = PreviewOverview.FolderStats(source, snapshot, skipped, measured, active);
                            sizes = measured;
                        }
                        part = stats;
                    }
                    else if (operation == "folder-page") part = Page(index, active);
                    else part = new { total = snapshot.Total, count = snapshot.Pages,
                        entries = snapshot.Total == 0 ? new List<PreviewOverview.Row>() : Page(1, active) };
                    if (!active()) throw new TimeoutException();
                    return part;
                }
            }
            finally
            {
                // Dispose synchronizes with the handoff below (including a
                // close between this check and Exit).
                Monitor.Exit(gate);
                if (closed) Drain();
            }
        }

        private List<PreviewOverview.Row> Page(int number, Func<bool> active)
        {
            var rows = snapshot.Page(number, active);
            for (int i = 0; i < rows.Count; ++i)
            {
                if (!rows[i].directory) continue;
                var row = rows[i].Copy(); // a published reply never mutates under its serializer
                PreviewOverview.Row measured;
                if (sizes != null && sizes.TryGetValue(row.name, out measured))
                { row.size = measured.size; row.partial = measured.partial; }
                else { row.sizeKnown = false; row.partial = true; }
                rows[i] = row;
            }
            return rows;
        }

        private void Drain()
        {
            if (!Monitor.TryEnter(gate)) return;
            try
            {
                if (snapshot != null) snapshot.Dispose();
                snapshot = null; sizes = null; stats = null;
            }
            finally { Monitor.Exit(gate); }
        }

        public void Dispose() { closed = true; Drain(); }
    }
}
