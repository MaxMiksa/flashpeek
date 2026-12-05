using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using System.Web.Script.Serialization;

internal static class MediaBoundaryTests
{
    static readonly string Self = typeof(MediaBoundaryTests).Assembly.Location;
    static readonly string Work = Path.GetDirectoryName(Self);
    static readonly string Mark = Path.Combine(Work, "worker-started");
    static readonly string Fail = Path.Combine(Work, "fail-after-writing");
    static readonly string Permit = Path.Combine(Work, "permit-frame-cancel");
    static readonly string Root = Path.Combine(Work, "requests");
    static readonly string Good = Path.Combine(Work, "good.mp4");
    static void Check(bool value, string why) { if (!value) throw new Exception(why); }
    static Dictionary<string,object> Read(PreviewRequest r)
    {
        return new JavaScriptSerializer().Deserialize<Dictionary<string,object>>(File.ReadAllText(r.RequestPath));
    }
    static void Clean()
    {
        Check(Directory.GetFileSystemEntries(Root).All(p => Directory.Exists(p) &&
            Path.GetFileName(p) == PreviewRequest.LeaseDirectoryName && !Directory.EnumerateFileSystemEntries(p).Any()),
            "request, derivative, temporary file, or lease survived disposal");
        using (File.Open(Good, FileMode.Open, FileAccess.ReadWrite, FileShare.None)) { }
    }

    // Real broker and subprocess; only the decoder is replaced to hold a
    // partial write open at a deterministic interruption point.
    static int StandIn(string[] args)
    {
        using (var scratch = File.Create(args[2]))
        {
            scratch.WriteByte(42);
            if (args[0] == "probe-or-poster") File.WriteAllBytes(args[6], new byte[] { 42 });
            if (File.Exists(Fail)) return 1;
            File.WriteAllText(Mark + ".tmp", Process.GetCurrentProcess().Id.ToString());
            File.Move(Mark + ".tmp", Mark);
            Thread.Sleep(30000);
        }
        return 1;
    }

    static int StandInFrame()
    {
        for (string line; (line = Console.ReadLine()) != null;)
        {
            var fields = line.Split('\t');
            if (fields.Length != 3) return 1;
            using (var scratch = File.Create(fields[2]))
            {
                scratch.WriteByte(42);
                File.WriteAllText(Mark + ".tmp", fields[0] + " " + Process.GetCurrentProcess().Id);
                if (File.Exists(Mark)) File.Replace(Mark + ".tmp", Mark, null);
                else File.Move(Mark + ".tmp", Mark);
                if (Console.ReadLine() != "cancel") return 1;
                if (fields[0] == "100" && !SpinWait.SpinUntil(() => File.Exists(Permit), 3000)) return 1;
            }
            Console.WriteLine("{\"status\":\"cancelled\"}");
        }
        return 0;
    }

    static void Notice(string worker, string input, string code, bool parts)
    {
        using (var r = PreviewRequest.Stage(input, Root, worker, sessionParts:parts, cliActions:true))
        {
            var data = Read(r);
            var notice = (Dictionary<string,object>)data["notice"];
            Check(Equals(notice["code"], code), Path.GetFileName(input) + ": " + notice["code"]);
            Check(!new[] {"media","image","poster","videoFrame","playbackPending","sessionParts"}.Any(data.ContainsKey),
                "unreadable stream advertised an asset or command");
            Check(Directory.GetFiles(Path.GetDirectoryName(r.RequestPath)).All(p => p == r.RequestPath),
                "unvalidated bytes retained by live notice");
        }
        Clean();
    }

    static void CancelPartial(Action<ManualResetEvent> operation)
    {
        bool killed = false;
        MediaWorker.ObserveExit = (pid, running, obsolete, code) => killed = running && obsolete && code != 0;
        try
        {
            using (var stop = new ManualResetEvent(false))
            {
                var task = Task.Run(() => operation(stop));
                try
                {
                    Check(SpinWait.SpinUntil(() => File.Exists(Mark) || task.IsCompleted, 5000) && File.Exists(Mark),
                        "worker did not reach its partial write");
                    using (var child = Process.GetProcessById(Int32.Parse(File.ReadAllText(Mark))))
                    {
                        Check(!child.HasExited, "worker exited before cancellation");
                        stop.Set();
                        Check(task.Wait(2000), "cancel did not return promptly");
                        Check(child.HasExited && killed, "broker returned without reaping superseded worker");
                    }
                }
                finally { stop.Set(); task.GetAwaiter().GetResult(); File.Delete(Mark); }
            }
        }
        finally { MediaWorker.ObserveExit = null; }
    }

    static void Run(string worker)
    {
        foreach (bool parts in new[] {false, true})
            foreach (string name in new[] {"audio-only.mp4", "unsupported.mp4"})
                Notice(worker, Path.Combine(Work, name), "video-track-unavailable", parts);
        File.WriteAllText(Fail, "");
        try { Notice(Self, Good, "media-failed", false); }
        finally { File.Delete(Fail); }
        Console.WriteLine("PASS audio-only, unsupported fourcc, and post-write failure: notices without video assets");

        for (int i = 0; i < 8; ++i)
        {
            bool current = true;
            int exits = 0;
            MediaWorker.ObserveExit = (pid, running, obsolete, code) => {
                Check(obsolete, "superseded worker recorded as current");
                exits++;
            };
            try
            {
                using (var stale = PreviewRequest.Stage(Good, Root, worker, () => current, begin: r => current = false))
                    Check(stale == null && exits == 1, "obsolete prepare published or worker never exited");
            }
            finally { MediaWorker.ObserveExit = null; }
            Clean();
        }
        CancelPartial(stop => {
            using (var stale = PreviewRequest.Stage(Good, Root, Self, () => !stop.WaitOne(0),
                cancellationSignals:new WaitHandle[] {stop}))
                Check(stale == null, "partial probe published");
        });
        Clean();
        Console.WriteLine("PASS eight rapid native cancellations and a partial probe: no outstanding requests or leases");

        string wrapper = Path.Combine(Work, "frame-worker.exe");
        File.Copy(worker, wrapper);
        using (var r = PreviewRequest.Stage(Good, Root, wrapper))
        {
            Check(Equals(Read(r)["videoFrame"], true), "valid selection failed after rapid cancel");
            string dir = Path.GetDirectoryName(r.RequestPath), command = Path.Combine(dir, "video-frame.json"),
                reply = Path.Combine(dir, "video-frame-result.json");
            File.WriteAllText(Path.Combine(dir, "ready"), "");
            File.Copy(Self, wrapper, true);
            Action<int, string> send = (revision, fields) => {
                File.WriteAllText(command, "{\"revision\":" + revision + "," + fields + "}");
                r.CheckVideoFrame(() => true);
            };
            Func<string, int> start = position => {
                string[] marker = null;
                Check(SpinWait.SpinUntil(() => {
                    r.CheckVideoFrame(() => true);
                    try { marker = File.ReadAllText(Mark).Split(' '); return marker[0] == position; }
                    catch (IOException) { return false; }
                }, 2000), "frame worker did not start position " + position);
                return Int32.Parse(marker[1]);
            };
            send(1, "\"positionMs\":100");
            using (var child = Process.GetProcessById(start("100")))
            {
                send(2, "\"positionMs\":200");
                send(3, "\"positionMs\":300");
                File.WriteAllText(Permit, "");
                Check(start("300") == child.Id && !child.HasExited && !File.Exists(reply) &&
                    Directory.GetFiles(dir, "video-frame-*.jpg").Length == 1,
                    "latest frame bypassed pending 200ms on the same process, without stale receipt/file");
                send(4, "\"cancel\":true");
                Check(SpinWait.SpinUntil(() => {
                    r.CheckVideoFrame(() => true);
                    return !Directory.GetFiles(dir, "video-frame-*.jpg").Any();
                }, 2000) && !File.Exists(reply) && !child.HasExited, "resume cancels extraction without retiring the decoder");
                send(5, "\"positionMs\":400");
                Check(start("400") == child.Id, "session reused after resume cancellation");
                r.CheckVideoFrame(() => false);
                Check(child.HasExited && !File.Exists(reply) && !Directory.GetFiles(dir, "video-frame-*.jpg").Any(),
                    "superseded session was reaped and partial writes were removed");
            }
            File.Delete(Mark);
            File.Delete(Permit);
            File.Copy(worker, wrapper, true);
            send(6, "\"positionMs\":0");
            Check(SpinWait.SpinUntil(() => { r.CheckVideoFrame(() => true); return File.Exists(reply); }, 3000),
                "replacement frame worker did not reply");
            var frame = new JavaScriptSerializer().Deserialize<Dictionary<string,object>>(File.ReadAllText(reply));
            Check(Equals(frame["revision"], 6) && Equals(frame["status"], "ok") &&
                File.Exists(Path.Combine(dir, (string)frame["asset"])), "next valid frame did not recover");
        }
        Clean();
        Console.WriteLine("PASS in-flight frame cancellation: child exited, partial JPEG removed, next revision succeeded");
    }

    public static int Main(string[] args)
    {
        try
        {
            if (args[0] == "probe-or-poster") return StandIn(args);
            if (args[0] == "video-frame-session") return StandInFrame();
            Run(args[0]);
            return 0;
        }
        catch (Exception error) { Console.Error.WriteLine(error); return 1; }
    }
}
