using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Collections;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;

// Benchmark-only host: stage real fixtures with Preview's production limits,
// then use the public request and marker protocol. Never act on open or save.
internal sealed class PreviewBenchmark
{
    private sealed class Command
    {
        public int id { get; set; }
        public string file { get; set; }
        public string action { get; set; }
        internal int Generation;
    }

    private readonly string viewer, worker, fixtures, root;
    private readonly bool comparison;
    private readonly Stopwatch clock = Stopwatch.StartNew();
    private readonly JavaScriptSerializer replies = new JavaScriptSerializer();
    private readonly BlockingCollection<Command> commands = new BlockingCollection<Command>();
    private PreviewImages cache = new PreviewImages();
    private PreviewRequest active;
    private int generation;

    private PreviewBenchmark(string viewer, string fixtures, bool comparison)
    {
        this.viewer = Path.GetFullPath(viewer);
        this.comparison = comparison;
        this.fixtures = Path.GetFullPath(fixtures);
        worker = Path.Combine(Path.GetDirectoryName(this.viewer), "PreviewMedia.exe");
        root = PreviewRequest.EnsureRoot();
    }

    private static int Main(string[] args)
    {
        if (args.Length != 2 && !(args.Length == 3 && args[2] == "--comparison")) return 2;
        Console.InputEncoding = Console.OutputEncoding = new UTF8Encoding(false);
        new PreviewBenchmark(args[0], args[1], args.Length == 3).Run();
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
        try
        {
            string line;
            while ((line = Console.ReadLine()) != null)
            {
                var command = parser.Deserialize<Command>(line);
                command.Generation = Interlocked.Increment(ref generation);
                commands.Add(command);
            }
        }
        finally
        {
            Interlocked.Increment(ref generation);
            commands.CompleteAdding();
            dispatch.Join();
            commands.Dispose();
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
                    ClearActive();
                if (!commands.TryTake(out command, active == null ? Timeout.Infinite : 25)) continue;
                try
                {
                    if (command.action == "reset")
                    {
                        ClearActive();
                        cache.Dispose();
                        cache = new PreviewImages();
                        Send(new { command.id, result = true });
                    }
                    else if (command.action == "close" || command.action == "play")
                    {
                        bool dismiss = active != null && active.CanDismiss();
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
        if (active != null) { active.Dispose(); active = null; }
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
        var request = PreviewRequest.Stage(file, root, worker, current, begin: candidate => {
            candidate.ForceNewWindow = comparison;
            launchAt = clock.Elapsed.TotalMilliseconds - start;
            candidate.Launch(viewer);
            launched = true;
        }, cache: cache);
        double stagedAt = clock.Elapsed.TotalMilliseconds - start;
        try
        {
            if (request != null && (launched || current()))
            {
                if (!launched) {
                    request.ForceNewWindow = comparison;
                    launchAt = clock.Elapsed.TotalMilliseconds - start;
                    request.Launch(viewer);
                }
                long deadline = clock.ElapsedMilliseconds + 2200;
                for (;; Thread.Sleep(15))
                {
                    if (request.Has("ready") && !request.Has("closed") && !request.Has("open") && !request.Has("failed"))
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
                        payload.TryGetValue("notice", out notice);
                        content = Describe(payload);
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
                        deadline = clock.ElapsedMilliseconds + 2200;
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
                        deadline = clock.ElapsedMilliseconds + 2200;
                    }
                    if (clock.ElapsedMilliseconds >= deadline) { outcome = "timeout"; reason = "no-ready-marker"; break; }
                }
            }
            else if (current()) { outcome = "rejected"; reason = "not-local-file"; }
        }
        finally
        {
            if (request != null)
            {
                try { request.Cancel(); }
                finally { request.Dispose(); }
            }
        }
        double elapsedMs = readyElapsed ?? clock.Elapsed.TotalMilliseconds - start;
        Send(new { command.id, result, elapsedMs, launchAt, stagedAt, parallel = launched,
            diagnostic = new { outcome, stage = "request", reason, recycled }, notice, content, frontendTrace });
    }

    private static object Describe(Dictionary<string, object> payload)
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
                content[key] = info;
            }
        return content;
    }
}
