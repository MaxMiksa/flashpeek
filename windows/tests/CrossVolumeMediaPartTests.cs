using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Linq;
using System.Threading;
using System.Web.Script.Serialization;

internal static class CrossVolumeMediaPartTests
{
    static readonly JavaScriptSerializer Json = new JavaScriptSerializer();
    static void Check(bool ok, string why)
    {
        if (!ok) throw new InvalidOperationException(why);
        Console.WriteLine("PASS " + why);
    }
    static Dictionary<string,object> Read(string path)
    {
        using (var stream = new FileStream(path,FileMode.Open,FileAccess.Read,FileShare.Read | FileShare.Delete))
        using (var reader = new StreamReader(stream)) return Json.Deserialize<Dictionary<string,object>>(reader.ReadToEnd());
    }
    static void Wait(Func<bool> condition, int ms = 12000)
    {
        if (!SpinWait.SpinUntil(condition, ms)) throw new TimeoutException("Timed out waiting for media test");
    }
    static void Post(PreviewRequest r, int revision, int index)
    {
        string dir = Path.GetDirectoryName(r.RequestPath);
        File.WriteAllText(Path.Combine(dir, "part-media-playback.json"), Json.Serialize(new {
            session = Path.GetFileName(dir), generation = 1, operation = "media-playback", revision, index }));
        r.CheckContentActions(() => true);
    }
    static string Reply(PreviewRequest r, int revision)
    {
        string path = Path.Combine(Path.GetDirectoryName(r.RequestPath), "part-media-playback-result.json");
        Dictionary<string,object> result = null;
        Wait(() => {
            try { result = Read(path); return Object.Equals(result["revision"], revision); }
            catch (IOException) { return false; } // Again after Windows' atomic ReplaceFile.
        });
        if (Object.Equals(result["status"], "ok"))
            Check(((Dictionary<string,object>)result["value"]).Count == 1 &&
                ((string)((Dictionary<string,object>)result["value"])["asset"]).StartsWith("media."),
                "reply contains only a staged basename");
        return (string)result["status"];
    }
    // The slow stand-in runs out of process with the real broker's deadline.
    // It leaves observable partial bytes and cannot finish on its own within the test.
    static int Worker(string source, string target)
    {
        string dir = Path.GetDirectoryName(typeof(CrossVolumeMediaPartTests).Assembly.Location);
        if (File.Exists(Path.Combine(dir, "bad-digest")))
        {
            File.Copy(source, target);
            Console.WriteLine("{\"sha256\":\"" + new string('0',64) + "\"}");
            return 0;
        }
        using (var scratch = File.Create(target))
        {
            scratch.WriteByte(42);
            string mark = Path.Combine(dir, "worker-start");
            File.WriteAllText(mark + ".tmp", Process.GetCurrentProcess().Id.ToString());
            File.Move(mark + ".tmp", mark);
            Thread.Sleep(30000);
        }
        return 1;
    }
    public static int Main(string[] args)
    {
        try { return Run(args); }
        catch (Exception e) { Console.Error.WriteLine(e.GetType().Name + ": " + e.Message + "\n" + e.StackTrace); return 1; }
    }
    static int Run(string[] args)
    {
        if (args[0] == "stage-playback-verified") return Worker(args[1], args[2]);
        if (args[0] == "probe-or-poster") { Thread.Sleep(15000); return 1; }
        string worker = args[0], work = args[1], video = args[2], audio = args[3], large = args[4];
        string root = Path.Combine(work, "requests");
        using (var hint = new ManualResetEvent(true))
        {
            int ignored;
            var clock = Stopwatch.StartNew();
            var status = MediaWorker.Probe(typeof(CrossVolumeMediaPartTests).Assembly.Location, video, "mp4", "video",
                () => true, new Dictionary<string,object>(), new WaitHandle[] { hint }, out ignored, Path.Combine(work,"unused.jpg"));
            Check(status == "timeout" && clock.ElapsedMilliseconds < 5000, "persistent change hints cannot keep a wedged probe alive");
        }
        Check(Path.GetPathRoot(root) != Path.GetPathRoot(video), "fixtures and staging are on different volumes");
        foreach (string input in new[] { video, large, audio })
        {
            bool isVideo = input != audio;
            bool preparing = false;
            using (var r = PreviewRequest.Stage(input, root, worker, begin: x => preparing = true, sessionParts:true))
            {
                var first = Read(r.RequestPath);
                string dir = Path.GetDirectoryName(r.RequestPath), asset = Path.Combine(dir, "media" + Path.GetExtension(input));
                Check(preparing && Object.Equals(first["playbackPending"],true) &&
                    Object.Equals(((Dictionary<string,object>)first["sessionParts"])["kind"], "media") &&
                    !((Dictionary<string,object>)first["media"]).ContainsKey("asset") &&
                    !File.Exists(asset) && !File.Exists(Path.Combine(dir,"media-playback.copy")) &&
                    (!isVideo || File.Exists(Path.Combine(dir,"media-cover.jpg")) &&
                        Object.Equals(((Dictionary<string,object>)first["media"])["cover"],true)),
                    Path.GetFileName(input) + ": parallel prepare, then validated first surface without copying");
                File.WriteAllText(Path.Combine(dir,"ready"), "");
                Post(r,1,1);
                Check(Reply(r,1) == "failed" && !File.Exists(asset), "out of range index cannot start playback");
                Post(r,2,0);
                Check(Reply(r,2) == "ok" && EqualFiles(asset,input), "verified complete copy survives publication");
                using (var sourceUnlocked = File.Open(input,FileMode.Open,FileAccess.Read,FileShare.None)) { }
                bool locked = false;
                try { using (File.Open(asset,FileMode.Open,FileAccess.Write,FileShare.ReadWrite)) {} }
                catch (IOException) { locked = true; }
                Check(locked, "copy remains immutable; original is no longer leased");
            }
            Check(Clean(root), "closing retires all session files");
        }
        string local = Path.Combine(work, "same.mp4");
        File.Copy(video,local);
        foreach (bool legacy in new[] { true, false })
        using (var r = PreviewRequest.Stage(legacy ? video : local,root,worker, sessionParts:!legacy))
        {
            var data = Read(r.RequestPath);
            string alias = Path.Combine(Path.GetDirectoryName(r.RequestPath), "media.mp4");
            PreviewEdit.Version v;
            using (var s = File.OpenRead(alias))
                Check(data.ContainsKey("media") && !data.ContainsKey("playbackPending") && !data.ContainsKey("sessionParts") &&
                    PreviewEdit.IsLocalHandle(s,alias,out v) && (legacy ? v.Links == 1 : v.Links == 2),
                    legacy ? "v1 complete cross-volume projection" : "same-volume playback snapshot; no part handshake");
        }
        // Probe using the real signed-format parser. Swap only the disposable
        // test worker, then drive the generic lane exactly as the client does.
        foreach (string scenario in new[] {"cancel","close","bad-digest"})
        {
            string wrapper = Path.Combine(work,"worker.exe");
            File.Copy(worker,wrapper,true);
            using (var r = PreviewRequest.Stage(video,root,wrapper,sessionParts:true))
            {
                string dir = Path.GetDirectoryName(r.RequestPath), mark = Path.Combine(work,"worker-start");
                File.WriteAllText(Path.Combine(dir,"ready"), "");
                File.Copy(typeof(CrossVolumeMediaPartTests).Assembly.Location,wrapper,true);
                if (scenario == "bad-digest") File.WriteAllText(Path.Combine(work,scenario), "");
                Post(r,1,0);
                if (scenario == "bad-digest")
                    Check(Reply(r,1) == "failed" && !File.Exists(Path.Combine(dir,"media.mp4")) &&
                        !File.Exists(Path.Combine(dir,"media-playback.copy")), "same-length output with wrong digest never unlocks playback");
                else
                {
                    Wait(() => File.Exists(mark));
                    using (var pid = Process.GetProcessById(Int32.Parse(File.ReadAllText(mark))))
                    {
                        Check(File.Exists(Path.Combine(dir,"media-playback.copy")) && !File.Exists(Path.Combine(dir,"media.mp4")),
                            "partial scratch exists but no playable asset");
                        var time = Stopwatch.StartNew();
                        if (scenario == "cancel") Post(r,2,-1); else r.Dispose();
                        Check(pid.WaitForExit(1200) && time.ElapsedMilliseconds < 1500, scenario + " kills running copy before native deadline");
                    }
                    Wait(() => !File.Exists(Path.Combine(dir,"media-playback.copy")));
                    Check(!File.Exists(Path.Combine(dir,"part-media-playback-result.json")), "preempted work cannot publish a result");
                    File.Delete(mark);
                    if (scenario == "cancel")
                    {
                        File.Copy(worker,wrapper,true);
                        Post(r,3,0);
                        Check(Reply(r,3) == "ok", "latest revision can recover after preemption");
                    }
                }
            }
            Check(Clean(root), scenario + " leaves no leases, markers or temporary assets");
        }
        return 0;
    }
    static bool EqualFiles(string a, string b)
    {
        using (var x = File.OpenRead(a))
        using (var y = File.OpenRead(b))
        using (var h = System.Security.Cryptography.SHA256.Create())
            return h.ComputeHash(x).SequenceEqual(h.ComputeHash(y));
    }
    static bool Clean(string root)
    {
        return !Directory.EnumerateFiles(root,"*",SearchOption.AllDirectories).Any() &&
            Directory.EnumerateDirectories(root).All(p => Path.GetFileName(p) == PreviewRequest.LeaseDirectoryName);
    }
}
