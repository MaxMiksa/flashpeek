using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Threading;

internal sealed partial class PreviewRequest
{
    internal const int ArchiveEntryLimit = 32 * 1024 * 1024;
    private const string ArchiveCommand = "archive-entry.json", ArchiveReply = "archive-entry-result.json";
    private const string ArchiveAssetPrefix = "archive-item-";
    private const string ArchivePageOperation = "archive-page";
    private static readonly string[] ArchiveOperations = { ArchivePageOperation };
    private static readonly string[] ArchiveMarkers = { ArchiveCommand, "archive-entry.tmp", ArchiveReply, "archive-entry-result.tmp" };
    private ArchiveSession archiveSession;
    private Action sessionWake;

    private sealed class ArchiveSession
    {
        internal string Format, Worker, LinkedPath, Asset, Prefix, RetiredPrefix;
        internal bool Raw;
        internal long Revision;
        internal PreviewEdit.Version Version;
        internal List<PreviewOverview.Row> Rows;
        internal PreviewOverview.Summary First, Index;
        internal readonly Dictionary<int, List<PreviewOverview.Row>> Published = new Dictionary<int, List<PreviewOverview.Row>>();
        internal PreviewRequest Preview;
    }

    internal sealed class ArchivePage
    {
        public List<PreviewOverview.Row> entries { get; set; }
        public bool more { get; set; }
    }

    internal static bool SafeEntryName(string name)
    {
        if (String.IsNullOrEmpty(name) || name.Length > 2048 || name.IndexOf('\\') >= 0) return false;
        var invalid = Path.GetInvalidFileNameChars();
        foreach (string part in name.Split('/'))
        {
            if (part.Length == 0 || part.Length > 255 || part == "." || part == ".." ||
                part.EndsWith(".", StringComparison.Ordinal) || part.EndsWith(" ", StringComparison.Ordinal) ||
                part.IndexOfAny(invalid) >= 0) return false;
            string stem = part.Split('.')[0].TrimEnd(' ').ToUpperInvariant();
            if (stem == "CON" || stem == "PRN" || stem == "AUX" || stem == "NUL" || stem == "CONIN$" || stem == "CONOUT$" ||
                stem.Length == 4 && (stem.StartsWith("COM", StringComparison.Ordinal) || stem.StartsWith("LPT", StringComparison.Ordinal)) &&
                "123456789¹²³".IndexOf(stem[3]) >= 0) return false;
        }
        return true;
    }

    private string StageArchive(FileStream stream, string decoderPath, string linkedPath, string ext, string worker,
        PreviewEdit.Version version, Dictionary<string, object> data, Func<bool> current, bool catalogOnly)
    {
        PreviewOverview.Summary overview;
        string failure = ReadArchiveCatalog(stream, decoderPath, ext, current, out overview);
        bool raw = false;
        if ((failure == "archive-unavailable" || failure == "invalid-archive") &&
            (ext == "gz" || ext == "bz2" || ext == "xz") &&
            !((string)data["name"]).EndsWith(".tar." + ext, StringComparison.OrdinalIgnoreCase) && RawSignature(stream, ext))
        {
            string name = Path.GetFileNameWithoutExtension((string)data["name"]);
            var row = new PreviewOverview.Row { name = PreviewOverview.DisplayName(name), sizeKnown = false };
            if (stream.Length <= ArchiveEntryLimit && SafeEntryName(name) && worker != null && File.Exists(worker) &&
                File.Exists(Path.Combine(Environment.SystemDirectory, "archiveint.dll"))) row.Selector = name;
            overview = new PreviewOverview.Summary("7z");
            overview.AddArchive(row);
            failure = null;
            raw = true;
        }
        if (failure != null) return failure;
        data["overview"] = overview;
        if (ext != "zip" && ext != "rar" && ext != "7z") data["archiveFormat"] = ext;
        bool paged = offerParts && !catalogOnly && overview.listLimited && !overview.timedOut;
        SetExtractable(overview.entries, ext, !catalogOnly && !overview.truncated);
        bool extractable = overview.entries.Exists(row => row.extractable) || paged && !overview.truncated;
        if (extractable) data["archiveEntry"] = true;
        if (paged || extractable)
        {
            archiveSession = new ArchiveSession { Format = ext, Worker = worker, Version = version,
                LinkedPath = linkedPath, Rows = overview.entries, Raw = raw, First = overview };
        }
        if (paged) OfferSessionParts(data, "archive", ArchiveOperations);
        return null;
    }

    private static string ReadArchiveCatalog(FileStream source, string path, string ext, Func<bool> current,
        out PreviewOverview.Summary overview, int rows = PreviewOverview.RowLimit, int prefix = PreviewOverview.RowLimit)
    {
        overview = null;
        if (ext == "zip") overview = PreviewOverview.Zip(source, current, rows);
        else if (ext == "rar") return PreviewRar.Read(source, current, out overview, rows);
        else if (ext != "tar" || !PreviewTar.TryRead(source, current, out overview, rows))
            using (PreviewOverview.PinParents(path))
                return ext == "7z" ? PreviewSevenZip.Read(source, path, current, out overview, rows) :
                    PreviewSevenZip.List(path, current, true, out overview, rows, prefix);
        return null;
    }

    private static void SetExtractable(List<PreviewOverview.Row> rows, string format, bool allow)
    {
        bool decoder = allow && (format != "rar" || File.Exists(Path.Combine(Environment.SystemDirectory, "tar.exe")));
        foreach (var row in rows)
            row.extractable = allow && row.Selector != null && (decoder || row.StoredOffset >= 0);
    }

    internal ArchivePage RequestArchivePage(int page, Func<bool> current)
    {
        const int size = PreviewOverview.RowLimit, limit = PreviewOverview.CatalogEntryLimit;
        var session = archiveSession;
        if (session == null || !session.First.listLimited || page < 2 || page > limit / size || !current()) return null;
        var first = session.First;
        int start = (page - 1) * size;
        if (!first.ForwardPrefix && start >= first.total) return null;
        string path;
        // Reauthorize the immutable source even when serving an already built index.
        using (var opened = OpenSnapshot(session.Version, session.LinkedPath, out path))
        {
            var source = opened is PreviewLinkedFile ? ((PreviewLinkedFile)opened).Stream : (FileStream)opened;
            var catalog = session.Index;
            if (catalog == null)
            {
                // Keep the existing bounded first pass for ZIP / RAR / 7z.
                // Forward-only readers stop at this page plus one lookahead;
                // never unpack members or scan the rest on behalf of the viewer.
                int rows = first.ForwardPrefix ? page * size : first.total;
                if (ReadArchiveCatalog(source, path, session.Format, current, out catalog, rows, rows) != null || !current() ||
                    catalog.kind != first.kind || catalog.timedOut ||
                    (!first.ForwardPrefix && (catalog.total != first.total || catalog.truncated != first.truncated)))
                    return null;
                if (!first.ForwardPrefix) session.Index = catalog;
            }
            int count = Math.Min(size, catalog.entries.Count - start);
            if (count <= 0 || !current()) return null;
            var entries = catalog.entries.GetRange(start, count);
            SetExtractable(entries, session.Format, !first.truncated && !catalog.truncated);
            return new ArchivePage { entries = entries, more = start + count < Math.Min(limit, catalog.total) };
        }
    }

    private PreviewOverview.Row PublishedArchiveRow(ArchiveSession session, int index)
    {
        if (index < 0) return null;
        if (index < session.Rows.Count) return session.Rows[index];
        lock (partsGate)
        {
            List<PreviewOverview.Row> page;
            int slot = index % PreviewOverview.RowLimit;
            return session.Published.TryGetValue(index / PreviewOverview.RowLimit + 1, out page) && slot < page.Count ?
                page[slot] : null;
        }
    }

    private void CancelArchivePage()
    {
        if (archiveSession == null || partLanes == null) return;
        lock (partsGate)
        {
            var lane = Array.Find(partLanes, l => l.Operation == ArchivePageOperation);
            if (lane == null) return;
            lane.Pending = null;
            if (runningPart != null && runningPart.Lane == lane) runningPart.Cancelled = true;
        }
    }

    private static bool RawSignature(FileStream stream, string ext)
    {
        byte[] header = new byte[6];
        stream.Position = 0;
        return Read(stream, header) == header.Length && (ext == "gz" ? header[0] == 31 && header[1] == 139 && header[2] == 8 :
            ext == "bz2" ? header[0] == 'B' && header[1] == 'Z' && header[2] == 'h' && header[3] >= '1' && header[3] <= '9' :
            header[0] == 0xfd && header[1] == '7' && header[2] == 'z' && header[3] == 'X' && header[4] == 'Z' && header[5] == 0);
    }

    // NSH's file API reads whole files. Keep the full verified asset for the
    // native decoder and v1 clients; expose only a bounded, immutable prefix
    // to the JS probe. These files never contain unverified decoder output.
    internal static int ArchiveProbeLimit(string name, string ext, long size)
    {
        if (size <= 8 * 1024 * 1024)
        {
            if (ext == "png") return 24;
            if (ext == "gif") return 10;
            if (ext == "webp") return 30;
            if (ext == "jpg" || ext == "jpeg") return JpegProbeLimit;
        }
        return TextNames.Contains(name) || TextExtensions.Contains(ext) ? 160 * 1024 : 0;
    }

    internal void CheckArchiveEntry(Func<bool> keepWorking, WaitHandle[] cancellation = null)
    {
        var session = archiveSession;
        if (session == null || !LiveSession()) return;
        if (session.Preview != null)
            session.Preview.CheckContentActions(() => LiveSession() && keepWorking() && !Has(ArchiveCommand), cancellation);
        string command = Path.Combine(directory, ArchiveCommand);
        if (!File.Exists(command)) return;
        long revision;
        Dictionary<string, object> payload;
        using (PreviewOverview.PinParents(directory))
        using (PreviewOverview.Pin(directory)) payload = TakeCommand(command, out revision);
        if (payload == null || revision <= session.Revision) return;
        session.Revision = revision;
        object entry;
        int index = payload.Count == 2 && payload.TryGetValue("index", out entry) && entry is int ? (int)entry : -1;
        var reply = new Dictionary<string, object> { { "revision", revision }, { "status", "invalid" } };
        string staged = null, pending = null, pendingPrefix = null;
        PreviewRequest preview = null;
        bool pendingCreated = false;
        Func<bool> current = () => LiveSession() && keepWorking();
        try
        {
            var row = PublishedArchiveRow(session, index);
            if (row != null && row.extractable)
            {
                string leaf = row.Selector.Substring(row.Selector.LastIndexOf('/') + 1);
                string suffix = Path.GetExtension(leaf).ToLowerInvariant();
                if (suffix.Length > 12 || !System.Text.RegularExpressions.Regex.IsMatch(suffix, @"^(\.[a-z0-9]+)?$")) suffix = "";
                string asset = ArchiveAssetPrefix + Guid.NewGuid().ToString("N") + suffix;
                pending = Path.Combine(directory, asset);
                reply["status"] = "failed";
                try
                {
                    using (PreviewOverview.PinParents(directory))
                    using (PreviewOverview.Pin(directory))
                    {
                        string decoderPath;
                        using (var opened = OpenSnapshot(session.Version, session.LinkedPath, out decoderPath))
                        using (PreviewOverview.PinParents(decoderPath))
                        {
                            var source = opened is PreviewLinkedFile ? ((PreviewLinkedFile)opened).Stream : (FileStream)opened;
                            string selector = session.Format == "rar" && row.StoredOffset < 0 ? RarSelector(decoderPath, row, current) : row.Selector;
                            bool ok;
                            long size;
                            using (var output = new FileStream(pending, FileMode.CreateNew, FileAccess.ReadWrite, FileShare.None))
                            {
                                pendingCreated = true;
                                ok = row.StoredOffset >= 0 ? CopyStored(source, row, output, current) :
                                    session.Raw ? PreviewSevenZip.ExtractRaw(session.Worker, decoderPath, session.Format, output, current) :
                                    session.Format == "zip" ? ExtractZip(source, index, row, output, current) :
                                        selector != null && PreviewSevenZip.Extract(decoderPath, selector, output, row.size, current);
                                size = output.Length;
                                int limit = ArchiveProbeLimit(leaf, suffix.TrimStart('.'), size);
                                if (ok && current() && limit > 0 && size > limit)
                                {
                                    output.Position = 0;
                                    var prefix = new byte[limit];
                                    if (Read(output, prefix) != limit) throw new EndOfStreamException();
                                    using (var probe = new FileStream(pending + ".head", FileMode.CreateNew, FileAccess.Write, FileShare.None))
                                    {
                                        pendingPrefix = pending + ".head";
                                        probe.Write(prefix, 0, limit);
                                    }
                                    reply["prefixBytes"] = limit;
                                }
                            }
                            if (ok && current())
                            {
                                string ext = suffix.TrimStart('.');
                                if (ext == "pdf" || PreviewOffice.Supports(ext) || PreviewOverview.IsArchive(ext) ||
                                    MediaWorker.PlaybackKind(ext) != null)
                                {
                                    preview = Stage(pending, Path.GetDirectoryName(directory), session.Worker,
                                        current: current, readOnly: true, language: (bool)metadata["zh"] ? "zh" : "en",
                                        cancellationSignals: cancellation, archiveName: leaf);
                                    if (preview == null) return;
                                    if (sessionWake != null) preview.Watch(sessionWake);
                                    reply["previewRequest"] = Path.GetFileName(Path.GetDirectoryName(preview.RequestPath));
                                }
                                reply["asset"] = asset;
                                reply["name"] = leaf;
                                reply["size"] = size;
                                reply["status"] = "ok";
                                staged = pending;
                            }
                        }
                    }
                }
                catch (TimeoutException) { reply["status"] = "timeout"; }
                catch (IOException) { }
                catch (InvalidDataException) { }
                catch (UnauthorizedAccessException) { }
                catch (Win32Exception) { }
                catch (NotSupportedException) { }
                catch (InvalidOperationException) { }
            }
            if (!current() || PreviewEdit.IsRedirected(directory)) return;
            if (staged != null && session.Asset != null)
            {
                // Keep the previous result if it is still in use; don't accumulate copies.
                try
                {
                    // Keep a busy asset and its matching prefix intact. At most
                    // one old prefix can remain if a slow reader still holds it.
                    if (session.RetiredPrefix != null) File.Delete(session.RetiredPrefix);
                    session.RetiredPrefix = null;
                    File.Delete(session.Asset);
                    if (session.Prefix != null)
                    {
                        try { File.Delete(session.Prefix); }
                        catch (IOException) { session.RetiredPrefix = session.Prefix; }
                    }
                }
                catch (IOException)
                {
                    staged = null;
                    reply = new Dictionary<string, object> { { "revision", revision }, { "status", "busy" } };
                }
            }
            using (PreviewOverview.PinParents(directory))
            using (PreviewOverview.Pin(directory)) PublishOperation("archive-entry", reply);
            if (staged != null)
            {
                if (session.Preview != null) session.Preview.Dispose();
                session.Preview = preview;
                preview = null;
                session.Asset = staged;
                session.Prefix = pendingPrefix;
                pendingPrefix = null;
                pending = null;
            }
        }
        finally
        {
            if (preview != null) preview.Dispose();
            if (pendingPrefix != null && !PreviewEdit.IsRedirected(directory)) File.Delete(pendingPrefix);
            if (pendingCreated && pending != null && !PreviewEdit.IsRedirected(directory)) File.Delete(pending);
        }
    }

    private static string RarSelector(string path, PreviewOverview.Row chosen, Func<bool> current)
    {
        PreviewOverview.Summary verified;
        // Reconcile the header-only catalog with the extractor's view. It also
        // rules out hardlinks/symlinks and ambiguous or escaped selectors.
        if (PreviewSevenZip.List(path, current, true, out verified, PreviewOverview.CatalogEntryLimit,
            PreviewOverview.CatalogEntryLimit) != null || verified.truncated) return null;
        var row = verified.entries.Find(x => x.Selector == chosen.Selector && x.size == chosen.size);
        return row == null ? null : row.Selector;
    }

    private static bool CopyStored(FileStream source, PreviewOverview.Row row, Stream output, Func<bool> current)
    {
        if (row.size < 0 || row.size > ArchiveEntryLimit || row.StoredOffset > source.Length - row.size) return false;
        var clock = Stopwatch.StartNew();
        var buffer = new byte[65536];
        uint crc = uint.MaxValue;
        source.Position = row.StoredOffset;
        for (long left = row.size; left > 0;)
        {
            if (!current() || clock.ElapsedMilliseconds >= 3500) throw new TimeoutException();
            int count = source.Read(buffer, 0, (int)Math.Min(left, buffer.Length));
            if (count == 0) return false;
            if (row.StoredCrc.HasValue) crc = PreviewOverview.UpdateCrc(crc, buffer, 0, count);
            output.Write(buffer, 0, count);
            left -= count;
        }
        return !row.StoredCrc.HasValue || ~crc == row.StoredCrc.Value;
    }

    private static bool ExtractZip(FileStream source, int index, PreviewOverview.Row row, Stream destination, Func<bool> current)
    {
        var clock = Stopwatch.StartNew();
        Func<bool> budget = () => current() && clock.ElapsedMilliseconds < 3500;
        var crcs = new List<uint>();
        var flags = PreviewOverview.CentralDirectory(source, budget, crcs);
        if (index >= flags.Count || flags[index] != 0) return false;
        source.Position = 0;
        using (var zip = new ZipArchive(source, ZipArchiveMode.Read, true))
        {
            if (zip.Entries.Count != flags.Count) return false;
            var item = zip.Entries[index];
            if (item.Length != row.size || item.CompressedLength != row.packed ||
                item.Length > ArchiveEntryLimit || item.CompressedLength > ArchiveEntryLimit) return false;
            using (var content = item.Open())
            {
                long remaining = item.Length;
                uint crc = System.UInt32.MaxValue;
                var bytes = new byte[65536];
                int count;
                while ((count = content.Read(bytes, 0, bytes.Length)) != 0)
                {
                    if (count > remaining) return false;
                    if (!budget()) throw new TimeoutException();
                    crc = PreviewOverview.UpdateCrc(crc, bytes, 0, count);
                    destination.Write(bytes, 0, count);
                    remaining -= count;
                }
                return remaining == 0 && ~crc == crcs[index];
            }
        }
    }
}
