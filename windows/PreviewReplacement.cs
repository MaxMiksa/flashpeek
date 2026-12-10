using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using System.Web.Script.Serialization;

internal sealed partial class PreviewRequest
{
    private bool readOnlyRequested, strictAccessRequested, cliActionsRequested, completeText, canReloadSource;
    private long navigationRevision, reloadRevision;
    private PreviewRequest replacement;
    private Stopwatch replacementAge;
    private ReplacementPreparation preparation;
    private volatile bool retiring;
    internal bool AwaitingReplacement { get { return replacement != null || preparation != null; } }
    internal ShellPreviewSelection ExplorerSelection { get; private set; }

    internal PreviewRequest TakeRecyclingReplacement(Func<bool> current)
    {
        if (replacement == null || !replacement.Has("recycle") || !current() ||
            Has("open") || Has("locate") || Has("failed") || Has("cancelled")) return null;
        var candidate = replacement;
        replacement = null;
        return candidate;
    }

    private void AddReplacementCapabilities(Dictionary<string, object> data, bool folder)
    {
        if (ExplorerSelection != null)
        {
            data["explorerSelection"] = new { position = ExplorerSelection.IndexOf(Original) + 1, count = ExplorerSelection.Count };
            data["navigable"] = new { previous = true, next = true };
        }
        // Legacy navigation still enumerates only on demand.
        else if (!folder || Path.GetDirectoryName(Original) != null)
            data["navigable"] = new { previous = true, next = true };
        canReloadSource = !folder && sourceVersion.HasValue;
        if (edit != null || canReloadSource) data["reloadable"] = true;
        if (canReloadSource) data["sourceChanges"] = true;
    }

    private bool Finished()
    {
        return retiring || Has("open") || Has("locate") || Has("closed") || Has("failed") || Has("cancelled");
    }

    private void DropReplacement(bool background = false)
    {
        var abandoned = replacement;
        replacement = null;
        if (abandoned == null) return;
        if (background) abandoned.Retire();
        else abandoned.Dispose();
    }

    private sealed class ReplacementPreparation
    {
        internal readonly int Authority;
        internal readonly string Operation;
        internal readonly long Revision;
        internal volatile bool Cancelled;
        internal Task<PreparedReplacement> Work;
        internal ReplacementPreparation(int authority, string operation, long revision)
        { Authority = authority; Operation = operation; Revision = revision; }
    }

    private sealed class PreparedReplacement
    {
        internal string Status = "invalid";
        internal PreviewRequest Request;
        internal int Steps;
    }

    private static readonly Queue<Action> retirements = new Queue<Action>();
    private static Thread retirementWorker;

    internal static bool HasRetirements { get { lock (retirements) return retirementWorker != null; } }

    internal void Retire()
    {
        retiring = true;
        EnqueueRetirement(Dispose);
    }

    private static void EnqueueRetirement(Action cleanup)
    {
        lock (retirements)
        {
            retirements.Enqueue(cleanup);
            if (retirementWorker != null) return;
            // Finish teardown even if the CLI has already reported "closed".
            retirementWorker = new Thread(() => {
                for (;;)
                {
                    Action work;
                    lock (retirements)
                    {
                        if (retirements.Count == 0) { retirementWorker = null; return; }
                        work = retirements.Dequeue();
                    }
                    try { work(); }
                    catch (IOException) { }
                    catch (UnauthorizedAccessException) { }
                }
            }) { Name = "FlashPeek request cleanup" };
            retirementWorker.Start();
        }
    }

    internal static void DrainRetirements()
    {
        Thread worker;
        lock (retirements) worker = retirementWorker;
        if (worker != null) worker.Join();
    }

    private void DrainReplacementPreparation()
    {
        var job = preparation;
        if (job == null) return;
        preparation = null;
        job.Cancelled = true;
        var result = job.Work.GetAwaiter().GetResult();
        if (result.Request != null) result.Request.Dispose();
    }

    // A fresh staging UUID is the next snapshot. The previous request owns it until
    // the viewer acknowledges it; merely writing a reply never retires the old draft.
    internal PreviewRequest CheckReplacement(string worker, Action wake, Func<bool> current,
        PreviewImages cache = null, int? backgroundAuthority = null)
    {
        if (replacement != null)
        {
            if (!Has("open") && !Has("locate") && !Has("failed") && !Has("cancelled") &&
                (replacement.Has("ready") || replacement.Has("closed") ||
                 replacement.Has("open") || replacement.Has("locate")))
            {
                var adopted = replacement;
                replacement = null;
                return adopted;
            }
            if (Finished() || replacement.Has("failed") || replacement.Has("blocked") ||
                replacementAge.ElapsedMilliseconds >= 15000) DropReplacement(backgroundAuthority.HasValue);
            else return null;
        }
        if (preparation != null)
        {
            var job = preparation;
            if (job.Authority != backgroundAuthority || !current() || Finished()) job.Cancelled = true;
            if (!job.Work.IsCompleted) return null;
            preparation = null;
            var result = job.Work.GetAwaiter().GetResult();
            if (job.Cancelled) { if (result.Request != null) result.Request.Retire(); }
            else CompleteReplacement(result, job.Operation, job.Revision, wake, () => !job.Cancelled && current(), true);
            return null;
        }
        if (!Has("ready") || Finished() || !current()) return null;
        bool reload = Has("reload.json");
        string operation = reload ? "reload" : "navigate";
        if (!reload && !Has("navigate.json")) return null;
        try
        {
            long revision;
            Dictionary<string, object> command;
            using (PreviewOverview.PinParents(directory))
            using (PreviewOverview.Pin(directory))
                command = TakeCommand(Path.Combine(directory, operation + ".json"), out revision);
            if (command == null || revision <= (reload ? reloadRevision : navigationRevision)) return null;
            if (reload) reloadRevision = revision;
            else navigationRevision = revision;

            if (backgroundAuthority.HasValue)
            {
                var job = new ReplacementPreparation(backgroundAuthority.Value, operation, revision);
                job.Work = Task.Run(() => PrepareReplacement(command, reload, worker, cache, () => !job.Cancelled));
                preparation = job;
                // Wake after task completion is observable to the service loop.
                job.Work.ContinueWith(_ => wake(), TaskScheduler.Default);
            }
            else CompleteReplacement(PrepareReplacement(command, reload, worker, cache, current),
                operation, revision, wake, current, false);
        }
        catch (IOException) { DropReplacement(backgroundAuthority.HasValue); }
        catch (UnauthorizedAccessException) { DropReplacement(backgroundAuthority.HasValue); }
        return null;
    }

    private PreparedReplacement PrepareReplacement(Dictionary<string, object> command, bool reload, string worker,
        PreviewImages cache, Func<bool> current)
    {
        var result = new PreparedReplacement();
        var deadline = Stopwatch.StartNew();
        // The scan polls only cancellation/authority and the deadline. Mailbox
        // markers are checked before and after enumeration, and again at handoff.
        Func<bool> scanning = () => !retiring && current() && deadline.ElapsedMilliseconds < 8000;
        Func<bool> staging = () => scanning() && !Finished();
        object direction;
        try
        {
            if (reload && command.Count == 1 && (edit != null || canReloadSource))
            {
                CancelArchivePage();
                result.Status = "failed";
                result.Request = StageReplacement(Original, worker, staging, cache, reload: true);
                if (result.Request == null && linkedSource != null && staging() && !ReadSourceVersion().HasValue)
                    result.Status = "unavailable";
            }
            else if (!reload && command.Count == 2 && command.TryGetValue("direction", out direction) &&
                (Object.Equals(direction, "previous") || Object.Equals(direction, "next")))
            {
                result.Status = "failed";
                bool previous = Object.Equals(direction, "previous");
                using (var linked = linkedSource == null ? null :
                    PreviewLinkedFile.TryOpenDirectory(Path.GetDirectoryName(Original), linkedSource.Parent))
                {
                    if (linkedSource == null || linked != null)
                    {
                        if (ExplorerSelection != null)
                        {
                            CancelArchivePage();
                            int index = ExplorerSelection.IndexOf(Original);
                            for (result.Steps = 1; result.Steps < ExplorerSelection.Count && staging(); ++result.Steps)
                            {
                                var target = ExplorerSelection.Adjacent(index, previous, result.Steps);
                                var scope = linked != null && String.Equals(Path.GetDirectoryName(target),
                                    Path.GetDirectoryName(Original), StringComparison.OrdinalIgnoreCase) ? linked.Identity : null;
                                result.Request = StageReplacement(target, worker, staging, cache, scope: scope);
                                if (result.Request != null) break;
                            }
                        }
                        else
                        {
                            var adjacent = FindAdjacent(scanning, staging, linked);
                            if (adjacent != null)
                            {
                                var target = previous ? adjacent.previous : adjacent.next;
                                if (target == null) result.Status = "unavailable";
                                else
                                {
                                    CancelArchivePage();
                                    result.Request = StageReplacement(target, worker, staging, cache,
                                        scope: linked == null ? null : linked.Identity);
                                }
                            }
                        }
                    }
                }
            }
        }
        catch (Exception error)
        {
            if (!(error is IOException || error is UnauthorizedAccessException || error is ArgumentException ||
                error is InvalidOperationException || error is NotSupportedException ||
                error is System.ComponentModel.Win32Exception || error is System.Runtime.InteropServices.COMException)) throw;
            result.Status = "failed";
        }
        if (result.Request != null && reload && (canReloadSource
            ? !result.Request.canReloadSource || result.Request.HasPreviewNotice : !result.Request.completeText))
        {
            result.Request.Dispose();
            result.Request = null;
        }
        return result;
    }

    private void CompleteReplacement(PreparedReplacement result, string operation, long revision, Action wake,
        Func<bool> current, bool background)
    {
        var candidate = result.Request;
        try
        {
            if (!current() || Finished()) return;
            if (candidate != null)
            {
                candidate.InheritWindow(this);
                candidate.Watch(wake);
                replacementAge = Stopwatch.StartNew();
                replacement = candidate;
                candidate = null;
                result.Status = "ok";
            }
            if (!current() || Finished()) { DropReplacement(background); return; }
            string id = replacement == null ? null : Path.GetFileName(replacement.directory);
            using (PreviewOverview.PinParents(directory))
            using (PreviewOverview.Pin(directory))
                if (!PublishReplacement(operation, revision, result.Status, id, result.Steps,
                    () => current() && !Finished())) DropReplacement(background);
        }
        catch (IOException) { DropReplacement(background); }
        catch (UnauthorizedAccessException) { DropReplacement(background); }
        finally
        {
            if (candidate != null)
            {
                if (background) candidate.Retire();
                else candidate.Dispose();
            }
        }
    }

    private PreviewRequest StageReplacement(string target, string worker, Func<bool> staging,
        PreviewImages cache, bool reload = false, PreviewLinkedFile.DirectoryIdentity scope = null)
    {
        if (!staging()) return null;
        bool switchingSelection = !reload && ExplorerSelection != null;
        try
        {
            // A fresh explicit selection may follow a verified link; a direct
            // snapshot cannot silently acquire that capability on reload.
            using (scope == null && !switchingSelection && linkedSource == null ? PreviewOverview.PinParents(target) : null)
                return Stage(target, Path.GetDirectoryName(directory), worker, current: staging,
                    cache: cache, readOnly: readOnlyRequested,
                    strictAccess: strictAccessRequested, cliActions: cliActionsRequested,
                    language: (bool)metadata["zh"] ? "zh" : "en", sessionParts: offerParts,
                    explorerSelection: ExplorerSelection, switchingSelection: switchingSelection,
                    expectedLinkedSource: reload ? linkedSource : null, linkedScope: scope);
        }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
    }

    private bool PublishReplacement(string operation, long revision, string status, string request, int steps,
        Func<bool> current)
    {
        string result = Path.Combine(directory, operation + "-result.json"), temp = result + ".tmp";
        File.Delete(temp);
        var payload = new JavaScriptSerializer().Serialize(request != null && steps > 1
            ? (object)new { revision, status, request, steps } : new { revision, status, request });
        using (var stream = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
        using (var writer = new StreamWriter(stream, Utf8)) writer.Write(payload);
        bool exists = File.Exists(result);
        if (!current()) { File.Delete(temp); return false; }
        if (exists) File.Replace(temp, result, null);
        else File.Move(temp, result);
        return true;
    }
}
