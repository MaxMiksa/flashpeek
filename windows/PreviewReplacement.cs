using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Threading;
using System.Web.Script.Serialization;

internal sealed partial class PreviewRequest
{
    private bool readOnlyRequested, strictAccessRequested, cliActionsRequested, completeText, canReloadSource;
    private long navigationRevision, reloadRevision;
    private PreviewRequest replacement;
    private Stopwatch replacementAge;
    internal bool AwaitingReplacement { get { return replacement != null; } }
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
        return Has("open") || Has("locate") || Has("closed") || Has("failed") || Has("cancelled");
    }

    private void DropReplacement()
    {
        var abandoned = replacement;
        replacement = null;
        if (abandoned != null) abandoned.Dispose();
    }

    // A fresh staging UUID is the next snapshot. The previous request owns it until
    // the viewer acknowledges it; merely writing a reply never retires the old draft.
    internal PreviewRequest CheckReplacement(string worker, Action wake, Func<bool> current,
        PreviewImages cache = null, WaitHandle[] cancellationSignals = null)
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
                replacementAge.ElapsedMilliseconds >= 15000) DropReplacement();
            else return null;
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

            object direction;
            string status = "invalid";
            int steps = 0;
            Func<bool> active = () => current() && !Finished();
            var deadline = Stopwatch.StartNew();
            Func<bool> staging = () => active() && deadline.ElapsedMilliseconds < 8000;
            PreviewRequest candidate = null;
            try
            {
                if (reload && command.Count == 1 && (edit != null || canReloadSource))
                {
                    CancelArchivePage();
                    status = "failed";
                    candidate = StageReplacement(Original, worker, staging, cache, cancellationSignals, reload: true);
                    if (candidate == null && linkedSource != null && staging() && !ReadSourceVersion().HasValue)
                        status = "unavailable";
                }
                else if (!reload && command.Count == 2 && command.TryGetValue("direction", out direction) &&
                    (Object.Equals(direction, "previous") || Object.Equals(direction, "next")))
                {
                    status = "failed";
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
                                for (steps = 1; steps < ExplorerSelection.Count && staging(); ++steps)
                                {
                                    var target = ExplorerSelection.Adjacent(index, previous, steps);
                                    var scope = linked != null && String.Equals(Path.GetDirectoryName(target),
                                        Path.GetDirectoryName(Original), StringComparison.OrdinalIgnoreCase) ? linked.Identity : null;
                                    candidate = StageReplacement(target, worker, staging, cache, cancellationSignals, scope: scope);
                                    if (candidate != null) break;
                                }
                            }
                            else
                            {
                                var adjacent = FindAdjacent(staging, linked);
                                if (adjacent != null)
                                {
                                    var target = previous ? adjacent.previous : adjacent.next;
                                    if (target == null) status = "unavailable";
                                    else
                                    {
                                        CancelArchivePage();
                                        candidate = StageReplacement(target, worker, staging, cache, cancellationSignals,
                                            scope: linked == null ? null : linked.Identity);
                                    }
                                }
                            }
                        }
                    }
                }
                if (candidate != null && (!reload || (canReloadSource
                    ? candidate.canReloadSource && !candidate.HasPreviewNotice
                    : candidate.completeText)))
                {
                    candidate.InheritWindow(this);
                    candidate.Watch(wake);
                    replacementAge = Stopwatch.StartNew();
                    replacement = candidate;
                    candidate = null;
                    status = "ok";
                }
                if (!active()) { DropReplacement(); return null; }
                string id = replacement == null ? null : Path.GetFileName(replacement.directory);
                using (PreviewOverview.PinParents(directory))
                using (PreviewOverview.Pin(directory))
                    PublishReplacement(operation, revision, status, id, steps);
            }
            finally { if (candidate != null) candidate.Dispose(); }
        }
        catch (IOException) { DropReplacement(); }
        catch (UnauthorizedAccessException) { DropReplacement(); }
        return null;
    }

    private PreviewRequest StageReplacement(string target, string worker, Func<bool> staging,
        PreviewImages cache, WaitHandle[] signals, bool reload = false, PreviewLinkedFile.DirectoryIdentity scope = null)
    {
        if (!staging()) return null;
        bool switchingSelection = !reload && ExplorerSelection != null;
        try
        {
            // A fresh explicit selection may follow a verified link; a direct
            // snapshot cannot silently acquire that capability on reload.
            using (scope == null && !switchingSelection && linkedSource == null ? PreviewOverview.PinParents(target) : null)
                return Stage(target, Path.GetDirectoryName(directory), worker, current: staging,
                    cache: cache, cancellationSignals: signals, readOnly: readOnlyRequested,
                    strictAccess: strictAccessRequested, cliActions: cliActionsRequested,
                    language: (bool)metadata["zh"] ? "zh" : "en", sessionParts: offerParts,
                    explorerSelection: ExplorerSelection, switchingSelection: switchingSelection,
                    expectedLinkedSource: reload ? linkedSource : null, linkedScope: scope);
        }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
    }

    private void PublishReplacement(string operation, long revision, string status, string request, int steps)
    {
        string result = Path.Combine(directory, operation + "-result.json"), temp = result + ".tmp";
        File.Delete(temp);
        var payload = new JavaScriptSerializer().Serialize(request != null && steps > 1
            ? (object)new { revision, status, request, steps } : new { revision, status, request });
        using (var stream = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
        using (var writer = new StreamWriter(stream, Utf8)) writer.Write(payload);
        if (File.Exists(result)) File.Replace(temp, result, null);
        else File.Move(temp, result);
    }
}
