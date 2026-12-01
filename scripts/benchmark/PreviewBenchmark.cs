using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Collections;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;

// Benchmark-only host: stage real fixtures with FlashPeek's production limits,
// then use the public request and marker protocol. Never act on open or save.
internal sealed class PreviewBenchmark
{
    private sealed class Command
    {
        public int id { get; set; }
        public string file { get; set; }
        public string action { get; set; }
        internal int Generation;
        internal long SupersededAt;
    }

    private readonly string viewer, worker, fixtures, root;
    private readonly bool comparison, loadingEval, lifecycle;
    private readonly Stopwatch clock = Stopwatch.StartNew();
    private readonly JavaScriptSerializer replies = new JavaScriptSerializer();
    private readonly BlockingCollection<Command> commands = new BlockingCollection<Command>();
    private PreviewImages cache = new PreviewImages();
    private PreviewRequest active;
    private bool activeParts;
    private bool closing;
    private readonly List<string> retired = new List<string>();
    private int generation;
    private readonly AutoResetEvent superseded = new AutoResetEvent(false);
    private readonly List<object> workerExits = new List<object>();

    private PreviewBenchmark(string viewer, string fixtures, string mode, string roaming)
    {
        this.viewer = Path.GetFullPath(viewer);
        comparison = mode == "--comparison";
        loadingEval = mode == "--loading-eval";
        lifecycle = mode == "--lifecycle";
        this.fixtures = Path.GetFullPath(fixtures);
        worker = Path.Combine(Path.GetDirectoryName(this.viewer), "FlashPeekMedia.exe");
        root = PreviewRequest.EnsureRoot(roaming: roaming);
    }

    private static int Main(string[] args)
    {
        if (args.Length != 2 && !(args.Length == 3 &&
            (args[2] == "--comparison" || args[2] == "--loading-eval")) &&
            !(args.Length == 4 && args[2] == "--lifecycle" &&
              String.Equals(args[3], Environment.GetEnvironmentVariable("FLASHPEEK_BENCH_ROAMING"),
              StringComparison.OrdinalIgnoreCase))) return 2;
        Console.InputEncoding = Console.OutputEncoding = new UTF8Encoding(false);
        new PreviewBenchmark(args[0], args[1], args.Length >= 3 ? args[2] : null, args.Length == 4 ? args[3] : null).Run();
        return 0;
    }

    private void Send(object value)
    {
        Console.WriteLine(replies.Serialize(value));
        Console.Out.Flush();
    }

    private void Run()
    {
        var dispatch = new Thread(Dispatch);
        dispatch.Start();
        var parser = new JavaScriptSerializer();
        Command previous = null;
        try
        {
            string line;
            while ((line = Console.ReadLine()) != null)
            {
                var command = parser.Deserialize<Command>(line);
                if (lifecycle && previous != null)
                    Interlocked.Exchange(ref previous.SupersededAt, clock.ElapsedTicks);
                command.Generation = command.action == "inspect-pdf-parts" || command.action == "inspect-office-part" ? Volatile.Read(ref generation)
                    : Interlocked.Increment(ref generation);
                if (lifecycle)
                {
                    previous = command;
                    superseded.Set();
                }
                commands.Add(command);
            }
        }
        finally
        {
            Interlocked.Increment(ref generation);
            commands.CompleteAdding();
            dispatch.Join();
            commands.Dispose();
            superseded.Dispose();
        }
    }

    private void Dispatch()
    {
        Send(new { type = "driver" });
        try
        {
            while (!commands.IsCompleted)
            {
                Command command;
                if (active != null && (active.Has("closed") || active.Has("open") || active.Has("failed")))
                {
                    bool closed = lifecycle && closing && active.Has("closed");
                    ClearActive();
                    if (lifecycle && closing)
                    {
                        closing = false;
                        Send(new { type = "terminal", closed });
                    }
                }
                if (!commands.TryTake(out command, active == null ? Timeout.Infinite : 25))
                {
                    if (loadingEval && active != null && (activeParts || active.HasPdf))
                    {
                        int revision = Volatile.Read(ref generation);
                        active.CheckContentActions(() => Volatile.Read(ref generation) == revision);
                    }
                    continue;
                }
                try
                {
                    if (loadingEval && command.action == "begin-folder-audit")
                    {
                        if (active != null) throw new InvalidOperationException("Reset before folder audit");
                        // Separate from ALL timed sessions, with its own ready marker and no UI.
                        var privateRoot = PreviewRequest.EnsureRoot(roaming: Path.Combine(Path.GetDirectoryName(fixtures), "folder-audit"));
                        active = PreviewRequest.Stage(Path.Combine(fixtures, "folder-wide-6000"), privateRoot,
                            worker, readOnly: true, sessionParts: true);
                        if (active == null) throw new InvalidOperationException("Folder audit staging failed");
                        activeParts = true;
                        File.WriteAllBytes(Path.Combine(Path.GetDirectoryName(active.RequestPath), "ready"), new byte[0]);
                        Send(new { command.id, auditRequest = active.RequestPath });
                    }
                    else if (loadingEval && command.action == "audit-cleanup")
                    {
                        ClearActive();
                        // Only this harness's own requests, never enumerate or clean real sessions.
                        Send(new { command.id, remaining = retired.FindAll(Directory.Exists).Count, checkedRequests = retired.Count });
                    }
                    else if (loadingEval && command.action == "inspect-office-part")
                    {
                        object receipt = null;
                        string ext = active == null ? null : Path.GetExtension(active.Original);
                        string op = ext == ".pptx" ? "office-slide" : ext == ".xlsx" ? "office-sheet" : ext == ".docx" ? "office-doc" : null;
                        if (op != null)
                        {
                            var dir = Path.GetDirectoryName(active.RequestPath);
                            var info = new FileInfo(Path.Combine(dir, "part-" + op + "-result.json"));
                            if (info.Exists && info.Length <= 768 * 1024)
                            using (var input = new FileStream(info.FullName, FileMode.Open, FileAccess.Read, FileShare.Read | FileShare.Delete))
                            using (var reader = new StreamReader(input))
                            {
                                var env = replies.Deserialize<Dictionary<string, object>>(reader.ReadToEnd());
                                if (Object.Equals(env["session"], Path.GetFileName(dir)) && Object.Equals(env["operation"], op) &&
                                    Object.Equals(env["generation"], 1) && Object.Equals(env["status"], "ok"))
                                    receipt = env["index"];
                            }
                        }
                        Send(new { command.id, receipt });
                    }
                    else if (loadingEval && command.action == "inspect-pdf-parts")
                    {
                        var receipts = new Dictionary<string, object>();
                        if (active != null)
                        {
                            foreach (string op in new[] { "pdf-page", "pdf-thumbnail" })
                            {
                                var path = Path.Combine(Path.GetDirectoryName(active.RequestPath), "part-" + op + "-result.json");
                                var file = new FileInfo(path);
                                if (!file.Exists || file.Length > 4096) continue;
                                var envelope = replies.Deserialize<Dictionary<string,object>>(File.ReadAllText(path));
                                receipts[op] = envelope;
                            }
                        }
                        Send(new { command.id, receipts });
                    }
                    else if (command.action == "reset")
                    {
                        ClearActive();
                        cache.Dispose();
                        cache = new PreviewImages();
                        Send(new { command.id, result = true });
                    }
                    else if (command.action == "close" || command.action == "play")
                    {
                        bool dismiss = active != null && active.CanDismiss();
                        closing = command.action == "close";
                        if (dismiss) active.Launch(viewer, true, command.action == "play");
                        Send(new { command.id, result = dismiss });
                    }
                    else Show(command);
                }
                catch (Exception error)
                {
                    if (!(error is IOException || error is UnauthorizedAccessException || error is ArgumentException ||
                        error is InvalidOperationException || error is System.ComponentModel.Win32Exception)) throw;
                    Send(new { command.id, error = true, diagnostic = new { outcome = "failed", stage = "driver", reason = "driver-error" } });
                }
            }
        }
        finally { ClearActive(); cache.Dispose(); }
    }

    private void ClearActive()
    {
        if (active != null)
        {
            if (loadingEval) retired.Add(Path.GetDirectoryName(active.RequestPath));
            active.Dispose(); active = null;
        }
        activeParts = false;
    }

    private void Show(Command command)
    {
        double start = clock.Elapsed.TotalMilliseconds;
        string file = Path.GetFullPath(command.file);
        if (!String.Equals(Path.GetDirectoryName(file), fixtures, StringComparison.OrdinalIgnoreCase))
            throw new ArgumentException("Use a file in the benchmark fixture directory.");
        Func<bool> current = () => command.Generation == Volatile.Read(ref generation);
        bool recycled = false, launched = false;
        string outcome = "cancelled", reason = "superseded";
        object notice = null;
        object content = null, frontendTrace = null;
        double? readyElapsed = null;
        string result = null;
        double launchAt = -1;
        bool started = current();
        double stagedAt;
        PreviewRequest request = null;
        if (lifecycle)
        {
            workerExits.Clear();
            MediaWorker.ObserveExit = (pid, running, obsolete, exitCode) => workerExits.Add(new {
                pid, running, obsolete, exitCode, afterSupersededMs = AfterSuperseded(command)
            });
        }
        try
        {
            request = PreviewRequest.Stage(file, root, worker, current, begin: candidate => {
                candidate.ForceNewWindow = comparison;
                launchAt = clock.Elapsed.TotalMilliseconds - start;
                candidate.Launch(viewer);
                launched = true;
            }, cache: cache, cancellationSignals: lifecycle ? new WaitHandle[] { superseded } : null,
                sessionParts: loadingEval || lifecycle);
            stagedAt = clock.Elapsed.TotalMilliseconds - start;
            if (request != null && (launched || current()))
            {
                if (!launched) {
                    request.ForceNewWindow = comparison;
                    launchAt = clock.Elapsed.TotalMilliseconds - start;
                    request.Launch(viewer);
                }
                int timeout = lifecycle ? 5000 : 2200;
                long deadline = clock.ElapsedMilliseconds + timeout;
                for (;; Thread.Sleep(15))
                {
                    if (lifecycle && !current()) break;
                    if (request.Has("ready") && !request.Has("closed") && !request.Has("open") && !request.Has("failed") &&
                        (!lifecycle || current()))
                    {
                        ClearActive();
                        active = request;
                        request = null;
                        result = active.CanDismiss() ? "dismissible" : "ready";
                        outcome = "ready";
                        reason = null;
                        // Like the old driver, time the marker, not JSON inspection.
                        readyElapsed = clock.Elapsed.TotalMilliseconds - start;
                        // Only the optional trace bundle populates this existing marker.
                        var presented = new FileInfo(Path.Combine(Path.GetDirectoryName(active.RequestPath), "presented"));
                        if (presented.Exists && presented.Length > 0 && presented.Length < 2048)
                            frontendTrace = replies.DeserializeObject(File.ReadAllText(presented.FullName));
                        var payload = replies.Deserialize<Dictionary<string, object>>(File.ReadAllText(active.RequestPath));
                        activeParts = loadingEval && payload.ContainsKey("sessionParts");
                        payload.TryGetValue("notice", out notice);
                        content = Describe(payload, loadingEval);
                        break;
                    }
                    if (!current()) break;
                    if (request.Has("blocked")) { outcome = "blocked"; reason = "unsaved-changes"; break; }
                    if (request.Has("failed"))
                    {
                        if (!request.HasImage) { outcome = "failed"; reason = "viewer-rejected"; break; }
                        var fallback = request.ImageFailure(current);
                        if (fallback == null) break;
                        request.Dispose();
                        request = fallback;
                        request.Launch(viewer);
                        deadline = clock.ElapsedMilliseconds + timeout;
                    }
                    if (request.Has("closed") || request.Has("open")) { reason = "closed"; break; }
                    if (!recycled && request.Has("recycle"))
                    {
                        using (var wait = new RecycleWait(request.RecyclePid(), clock.ElapsedMilliseconds))
                        {
                            while (!wait.Exited(clock.ElapsedMilliseconds) && wait.Remaining(clock.ElapsedMilliseconds) > 0)
                                Thread.Sleep(15);
                            if (!current()) break;
                            if (!wait.Exited(clock.ElapsedMilliseconds))
                            { outcome = "timeout"; reason = "recycle-timeout"; break; }
                        }
                        recycled = true;
                        request.Launch(viewer);
                        deadline = clock.ElapsedMilliseconds + timeout;
                    }
                    if (clock.ElapsedMilliseconds >= deadline) { outcome = "timeout"; reason = "no-ready-marker"; break; }
                }
            }
            else if (current()) { outcome = "rejected"; reason = "not-local-file"; }
        }
        finally
        {
            if (lifecycle) MediaWorker.ObserveExit = null;
            if (request != null)
            {
                if (loadingEval) retired.Add(Path.GetDirectoryName(request.RequestPath));
                try { request.Cancel(); }
                finally { request.Dispose(); }
            }
        }
        double elapsedMs = readyElapsed ?? clock.Elapsed.TotalMilliseconds - start;
        var diagnostic = new { outcome, stage = "request", reason, recycled };
        if (lifecycle)
            Send(new { command.id, result, elapsedMs, launchAt, stagedAt, parallel = launched,
                diagnostic, notice, content, frontendTrace, lifecycle = new {
                    started, cancelledAfterMs = outcome == "cancelled" ? AfterSuperseded(command) : null,
                    workers = workerExits.ToArray()
                } });
        else
            Send(new { command.id, result, elapsedMs, launchAt, stagedAt, parallel = launched,
                diagnostic, notice, content, frontendTrace });
    }

    private double? AfterSuperseded(Command command)
    {
        long when = Interlocked.Read(ref command.SupersededAt);
        return when == 0 ? (double?)null : (clock.ElapsedTicks - when) * 1000.0 / Stopwatch.Frequency;
    }

    private static object Describe(Dictionary<string, object> payload, bool loadingEval)
    {
        var content = new Dictionary<string, object>();
        foreach (string key in new[] { "width", "height", "imageWidth", "imageHeight", "page", "pageCount",
            "poster", "bodyFormat", "truncated" })
        {
            object value;
            if (payload.TryGetValue(key, out value)) content[key] = value;
        }
        object item;
        foreach (string key in new[] { "image", "body", "textPaging", "folderPages" })
            if (payload.ContainsKey(key)) content[key] = true;
        if (loadingEval && payload.TryGetValue("folderPages", out item)) content["folderPages"] = item;
        if (loadingEval && payload.TryGetValue("sessionParts", out item)) content["sessionParts"] = item;
        if (loadingEval && payload.TryGetValue("officeParts", out item))
        {
            var parts = item as Dictionary<string, object>;
            if (parts != null && parts.ContainsKey("count")) content["officeCount"] = parts["count"];
            var slides = payload.ContainsKey("officeSlides") ? payload["officeSlides"] as ICollection : null;
            int frames = 0;
            if (slides != null) foreach (var slide in slides)
                if (slide is Dictionary<string, object> && ((Dictionary<string, object>)slide).ContainsKey("frame")) frames++;
            content["officeInitialFrames"] = frames;
        }
        foreach (string key in new[] { "officeSheets", "officeSlides", "officeImages" })
            if (payload.TryGetValue(key, out item) && item is ICollection) content[key] = ((ICollection)item).Count;
        foreach (string key in new[] { "media", "overview" })
            if (payload.TryGetValue(key, out item) && item is Dictionary<string, object>)
            {
                var data = (Dictionary<string, object>)item;
                var info = new Dictionary<string, object>();
                foreach (string field in new[] { "kind", "width", "height", "cover", "durationMs", "files", "folders",
                    "truncated", "listLimited" })
                    if (data.TryGetValue(field, out item)) info[field] = item;
                if (loadingEval && key == "overview" && data.TryGetValue("entries", out item) && item is ICollection)
                    info["firstPageRows"] = ((ICollection)item).Count;
                content[key] = info;
            }
        return content;
    }
}
