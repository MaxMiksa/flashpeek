using System;
using System.Collections.Concurrent;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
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
    private readonly Stopwatch clock = Stopwatch.StartNew();
    private readonly JavaScriptSerializer replies = new JavaScriptSerializer();
    private readonly BlockingCollection<Command> commands = new BlockingCollection<Command>();
    private PreviewImages cache = new PreviewImages();
    private PreviewRequest active;
    private int generation;

    private PreviewBenchmark(string viewer, string fixtures)
    {
        this.viewer = Path.GetFullPath(viewer);
        this.fixtures = Path.GetFullPath(fixtures);
        worker = Path.Combine(Path.GetDirectoryName(this.viewer), "PreviewMedia.exe");
        root = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData),
            "dev.preview.benchmark", "requests");
    }

    private static int Main(string[] args)
    {
        if (args.Length != 2) return 2;
        Console.InputEncoding = Console.OutputEncoding = new UTF8Encoding(false);
        new PreviewBenchmark(args[0], args[1]).Run();
        return 0;
    }

    private void Send(object value) { Console.WriteLine(replies.Serialize(value)); }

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
                    else if (command.action == "close")
                    {
                        bool dismiss = active != null && active.CanDismiss();
                        if (dismiss) active.Launch(viewer, true);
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
        string result = null;
        var request = PreviewRequest.Stage(file, root, worker, current, begin: candidate => {
            candidate.Launch(viewer);
            launched = true;
        }, cache: cache);
        try
        {
            if (request != null && (launched || current()))
            {
                if (!launched) request.Launch(viewer);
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
                        var payload = replies.Deserialize<Dictionary<string, object>>(File.ReadAllText(active.RequestPath));
                        payload.TryGetValue("notice", out notice);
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
        double elapsedMs = clock.Elapsed.TotalMilliseconds - start;
        Send(new { command.id, result, elapsedMs, diagnostic = new { outcome, stage = "request", reason, recycled }, notice });
    }
}
