using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Threading;

internal sealed partial class PreviewRequest
{
    // One request UUID owns its producer and staging. No worker is started
    // until a validated requestPart arrives; neither pool nor handles are global.
    private bool offerParts;
    private string partSession;
    private PartLane[] partLanes;
    private static readonly string[] FolderOperations = { "folder-page", "folder-index", "folder-stats" };
    private static readonly string[] PdfOperations = { "pdf-page", "pdf-text", "pdf-thumbnail" };
    private static readonly string[] OfficeOperations = { "office-slide", "office-sheet", "office-doc" };
    private static readonly string[] MediaOperations = { "media-playback" };
    private static readonly string[] SqliteOperations = { "sqlite-table" };
    private sealed class PartLane
    {
        internal string Operation;
        internal long Revision;
        internal PartJob Pending;
    }
    private sealed class PartJob
    {
        internal PartLane Lane;
        internal long Revision;
        internal int Index;
        internal Func<bool> Current;
        internal volatile bool Cancelled;
    }
    private readonly object partsGate = new object();
    private Thread partsWorker;
    private PartJob runningPart;
    private volatile bool partsClosed;

    private void OfferSessionParts(Dictionary<string, object> data, bool folder)
    {
        OfferSessionParts(data, folder ? "folder" : "pdf", folder ? FolderOperations : PdfOperations);
    }

    private void OfferSessionParts(Dictionary<string, object> data, string kind, string[] operations)
    {
        partSession = Path.GetFileName(directory);
        data["sessionParts"] = new { version = 1, session = partSession, generation = 1, kind };
        partLanes = Array.ConvertAll(operations, op => new PartLane { Operation = op });
    }

    // The host loop handles close, draft and replacement before calling here.
    // It only claims short commands; enumeration/decoding never block the loop.
    private void CheckSessionParts(Func<bool> current)
    {
        if (partsClosed || !LiveSession() || !current()) return;
        // Drain lower channels first so a foreground command in the same
        // delivery batch can invalidate already-queued thumbnail work.
        for (int i = partLanes.Length - 1; i >= 0; --i)
        {
            var lane = partLanes[i];
            string stem = Path.Combine(directory, "part-" + lane.Operation);
            if (!File.Exists(stem + ".json")) continue;
            using (PreviewOverview.PinParents(directory))
            using (PreviewOverview.Pin(directory))
            {
                long revision;
                // Rename before reading: a concurrent latest-wins write must
                // not be deleted when we finish consuming the previous command.
                try { File.Move(stem + ".json", stem + ".work"); }
                catch (FileNotFoundException) { continue; }
                Dictionary<string, object> command;
                try { command = TakeCommand(stem + ".work", out revision, 512); }
                finally { File.Delete(stem + ".work"); }
                object id, generation, operation, index;
                if (command == null || revision <= lane.Revision ||
                    !command.TryGetValue("session", out id) || !Object.Equals(id, partSession) ||
                    !command.TryGetValue("generation", out generation) || !Object.Equals(generation, 1) ||
                    !command.TryGetValue("operation", out operation) || !Object.Equals(operation, lane.Operation) ||
                    !command.TryGetValue("index", out index) || !(index is int) ||
                    (int)index < (lane.Operation == "pdf-thumbnail" || Array.IndexOf(OfficeOperations, lane.Operation) >= 0 ? -2 : -1)) continue;
                int[] retain = null;
                if (command.Count != 5)
                {
                    object raw;
                    if (command.Count != 6 || lane.Operation != "pdf-thumbnail" || !command.TryGetValue("retain", out raw)) continue;
                    var pages = raw as System.Collections.IList;
                    if (pages == null || pages.Count > 16) continue;
                    retain = new int[pages.Count];
                    bool valid = true;
                    for (int n = 0; n < pages.Count; n++)
                    {
                        if (!(pages[n] is int) || (int)pages[n] < 1 || (int)pages[n] > pdf.Count) { valid = false; break; }
                        retain[n] = (int)pages[n];
                    }
                    if (!valid || (int)index > 0 && Array.IndexOf(retain, (int)index) < 0) continue;
                }
                List<PreviewImages.Lease> retired = null;
                lock (partsGate)
                {
                    lane.Revision = revision;
                    if (retain != null) retired = DetachPdfThumbnails(retain);
                    lane.Pending = null;
                    if (runningPart != null && runningPart.Lane == lane) runningPart.Cancelled = true;
                    // Office -2 is a worker job: retire raster leases only after
                    // the overtaken producer has unwound, never on the input thread.
                    if ((int)index == -1 || (int)index == -2 && lane.Operation == "pdf-thumbnail")
                    {
                        if (retain == null && (int)index == -2) retired = DetachPdfThumbnails(new int[0]);
                    }
                    else
                    {
                        lane.Pending = new PartJob { Lane = lane, Revision = revision, Index = (int)index,
                            Current = lane.Operation == ArchivePageOperation || lane.Operation == "media-playback" ? current : null };
                        if (lane.Operation == "pdf-page")
                            foreach (var lower in partLanes)
                                if (lower != lane && lower.Pending != null) lower.Pending.Cancelled = true;
                        if (runningPart != null && Array.IndexOf(partLanes, runningPart.Lane) > Array.IndexOf(partLanes, lane))
                            runningPart.Cancelled = true;
                    }
                }
                // File reclamation is scheduled after both session locks are
                // released; a reader denying delete cannot stall commands.
                if (retired != null) foreach (var tile in retired) tile.Dispose();
                if ((int)index == -1 && lane.Operation == "media-playback") CancelMediaPlayback();
            }
        }
        lock (partsGate)
        {
            if (partsWorker != null || !Array.Exists(partLanes, l => l.Pending != null)) return;
            partsWorker = new Thread(DrainParts) { IsBackground = true, Name = "FlashPeek read-only session" };
            partsWorker.Start();
        }
    }

    private void DrainParts()
    {
        for (;;)
        {
            PartJob job;
            lock (partsGate)
            {
                var lane = Array.Find(partLanes, l => l.Pending != null);
                if (partsClosed || lane == null) { partsWorker = null; return; }
                job = runningPart = lane.Pending;
                lane.Pending = null;
            }
            try { RunPart(job); }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
            finally { lock (partsGate) runningPart = null; }
        }
    }

    private void RunPart(PartJob job)
    {
        var clock = Stopwatch.StartNew();
        long checkAgain = 0;
        Func<bool> live = () => {
            if (partsClosed || job.Cancelled) return false;
            if (!PartHostCurrent(job)) { job.Cancelled = true; return false; }
            if (clock.ElapsedMilliseconds < checkAgain) return true;
            if (!LiveSession()) { job.Cancelled = true; return false; }
            checkAgain = clock.ElapsedMilliseconds + 12;
            return true;
        };
        string operation = job.Lane.Operation;
        object value = null;
        using (PreviewOverview.PinParents(directory))
        using (PreviewOverview.Pin(directory))
        {
            try
            {
                if (live())
                {
                    if (operation.StartsWith("office-", StringComparison.Ordinal))
                    {
                        if (job.Index == -2) { ReleaseOfficeAssets(); return; }
                        value = RequestOfficePart(operation, job.Index, live);
                    }
                    else if (operation == "media-playback") value = RequestMediaPart(job.Index, live);
                    else if (operation == "sqlite-table") value = RequestSqlitePart(job.Index, live);
                    else if (operation == ArchivePageOperation) value = RequestArchivePage(job.Index, live);
                    else if (operation.StartsWith("pdf-", StringComparison.Ordinal)) value = RequestPdfPart(operation, job.Index, live);
                    else value = RequestFolderPart(Original, directory, operation, job.Index, live);
                }
            }
            catch (Exception e)
            {
                if (!(e is IOException || e is InvalidDataException || e is UnauthorizedAccessException ||
                    e is InvalidOperationException || e is TimeoutException || e is ArgumentException ||
                    e is System.ComponentModel.Win32Exception || e is OperationCanceledException ||
                    e is NotSupportedException || e is System.Xml.XmlException)) throw;
            }
            // Some v1 readers (including the .NET and Python file APIs) open
            // the previous receipt without FILE_SHARE_DELETE. Losing a single
            // replace otherwise looks like a decoder timeout to the new reader.
            string result = Path.Combine(directory, "part-" + operation + "-result.json");
            string temp = Path.ChangeExtension(result, ".tmp");
            var reply = new { session = partSession, generation = 1, operation, revision = job.Revision, index = job.Index,
                status = job.Cancelled ? "cancelled" : value == null ? "failed" : "ok", value = job.Cancelled ? null : value };
            File.Delete(temp);
            try
            {
                using (var output = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
                using (var writer = new StreamWriter(output, Utf8))
                    writer.Write(new System.Web.Script.Serialization.JavaScriptSerializer().Serialize(reply));
                for (int attempt = 0; ; attempt++)
                {
                    lock (partsGate)
                    {
                        if (partsClosed || job.Revision != job.Lane.Revision || !LiveSession() ||
                            !PartHostCurrent(job) ||
                            job.Cancelled && reply.status != "cancelled") return;
                        try
                        {
                            if (File.Exists(result)) File.Replace(temp, result, null);
                            else File.Move(temp, result);
                            var archivePage = value as ArchivePage;
                            if (archivePage != null && !job.Cancelled && archivePage.entries.Exists(row => row.extractable))
                                archiveSession.Published[job.Index] = archivePage.entries;
                            return;
                        }
                        catch (IOException e)
                        {
                            int code = e.HResult & 0xffff;
                            if (attempt >= 16 || (code != 32 && code != 33)) throw;
                        }
                    }
                    Thread.Sleep(8); // No filesystem retry sleeps on the host/close path.
                }
            }
            finally { File.Delete(temp); }
        }
    }

    private static bool PartHostCurrent(PartJob job)
    {
        if (job.Current == null) return true;
        // The host can release its runner/process handle while the cancelled
        // archive worker is unwinding.
        try { return job.Current(); }
        catch (InvalidOperationException) { return false; }
        catch (System.ComponentModel.Win32Exception) { return false; }
    }

    private void CloseSessionParts()
    {
        if (partLanes == null && folderLease == null) { CloseOfficeParts(); CloseMediaParts(); return; }
        Thread worker;
        lock (partsGate)
        {
            partsClosed = true;
            if (runningPart != null) runningPart.Cancelled = true;
            if (partLanes != null) foreach (var lane in partLanes) lane.Pending = null;
            worker = partsWorker;
        }
        if (worker != null) worker.Join();
        CloseOfficeParts();
        CloseMediaParts();
        if (folderLease != null) ReleaseSessionFolder();
    }

    private void CleanPartMarkers()
    {
        foreach (var operations in new[] { FolderOperations, PdfOperations, OfficeOperations, MediaOperations, SqliteOperations, ArchiveOperations })
            foreach (var op in operations)
                foreach (var suffix in new[] { ".tmp", ".json", ".work", "-result.tmp", "-result.json" })
                    File.Delete(Path.Combine(directory, "part-" + op + suffix));
    }
}
