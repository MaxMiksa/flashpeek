using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Net;
using System.Net.Sockets;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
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
        using (var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read | FileShare.Delete))
        using (var reader = new StreamReader(stream)) return Json.Deserialize<Dictionary<string,object>>(reader.ReadToEnd());
    }
    static Dictionary<string,object> Reply(string dir, string stem, int revision, Action pump = null)
    {
        string path = Path.Combine(dir, stem + "-result.json");
        Dictionary<string,object> result = null;
        if (!SpinWait.SpinUntil(() => {
            if (pump != null) pump();
            try { result = Read(path); return Object.Equals(result["revision"], revision); }
            catch (IOException) { return false; }
        }, 5000)) throw new TimeoutException("No receipt for " + stem);
        return result;
    }
    static void Post(PreviewRequest r, int revision, int index)
    {
        string dir = Path.GetDirectoryName(r.RequestPath);
        File.WriteAllText(Path.Combine(dir, "part-media-playback.json"), Json.Serialize(new {
            session = Path.GetFileName(dir), generation = 1, operation = "media-playback", revision, index }));
        r.CheckContentActions(() => true);
    }
    static Uri Playback(PreviewRequest r, string dir)
    {
        Post(r, 2, 0);
        var reply = Reply(dir, "part-media-playback", 2);
        var value = reply["value"] as Dictionary<string,object>;
        Uri url;
        if (!Object.Equals(reply["status"], "ok") || value == null || value.Count != 1 || !value.ContainsKey("url") ||
            !Uri.TryCreate(value["url"] as string, UriKind.Absolute, out url)) throw new IOException("No playback URL.");
        Check(url.Scheme == "http" && url.Host == "127.0.0.1" && url.Port > 0 &&
            System.Text.RegularExpressions.Regex.IsMatch(url.PathAndQuery, @"\A/flashpeek-media/[0-9a-f]{64}/media\.[a-z0-9]+\z"),
            "receipt contains only an opaque loopback URL");
        return url;
    }
    sealed class Response
    {
        internal int Status;
        internal readonly Dictionary<string,string> Headers = new Dictionary<string,string>(StringComparer.OrdinalIgnoreCase);
        internal byte[] Body;
    }
    static TcpClient Open(Uri url, string method, string range, string path = null, string authority = null)
    {
        var client = new TcpClient { ReceiveTimeout = 3000, SendTimeout = 3000, ReceiveBufferSize = 8192 };
        try
        {
            client.Connect(IPAddress.Loopback, url.Port);
            byte[] request = Encoding.ASCII.GetBytes(method + " " + (path ?? url.AbsolutePath) + " HTTP/1.1\r\nHost: " +
                (authority ?? url.Authority) + "\r\n" + (range == null ? "" : "Range: " + range + "\r\n") + "\r\n");
            client.GetStream().Write(request, 0, request.Length);
            return client;
        }
        catch { client.Close(); throw; }
    }
    static Response Get(Uri url, string range = null, string method = "GET", string path = null, string authority = null)
    {
        using (var client = Open(url, method, range, path, authority))
        {
            var input = client.GetStream();
            var head = new StringBuilder();
            while (head.Length < 8192)
            {
                int b = input.ReadByte();
                if (b < 0) throw new EndOfStreamException();
                head.Append((char)b);
                int n = head.Length;
                if (n >= 4 && head[n - 4] == '\r' && head[n - 3] == '\n' && head[n - 2] == '\r' && head[n - 1] == '\n') break;
            }
            var lines = head.ToString().Split(new[] { "\r\n" }, StringSplitOptions.RemoveEmptyEntries);
            var result = new Response { Status = Int32.Parse(lines[0].Split(' ')[1], CultureInfo.InvariantCulture) };
            foreach (var line in lines.Skip(1))
            {
                int i = line.IndexOf(':');
                result.Headers.Add(line.Substring(0, i), line.Substring(i + 1).Trim());
            }
            // Every test response is intentionally small, even when the source is large.
            using (var body = new MemoryStream())
            {
                var buffer = new byte[4096];
                int n;
                while ((n = input.Read(buffer, 0, buffer.Length)) != 0)
                {
                    body.Write(buffer, 0, n);
                    if (body.Length > 1024 * 1024) throw new IOException("Unexpected entire file response.");
                }
                result.Body = body.ToArray();
            }
            return result;
        }
    }
    static bool ExactRange(Response r, string input, long offset, int count)
    {
        using (var reader = new BinaryReader(File.OpenRead(input)))
        {
            reader.BaseStream.Position = offset;
            return r.Status == 206 && r.Headers["Content-Range"] ==
                string.Format(CultureInfo.InvariantCulture, "bytes {0}-{1}/{2}", offset, offset + count - 1, reader.BaseStream.Length) &&
                r.Headers["Content-Length"] == count.ToString(CultureInfo.InvariantCulture) &&
                r.Body.SequenceEqual(reader.ReadBytes(count));
        }
    }
    static bool Locked(string path)
    {
        try { using (File.Open(path, FileMode.Open, FileAccess.Write, FileShare.ReadWrite)) { } }
        catch (IOException e) { return (e.HResult & 0xffff) == 32; }
        return false;
    }
    static bool Released(Uri url, string source)
    {
        try { using (var client = new TcpClient()) client.Connect(IPAddress.Loopback, url.Port); }
        catch (SocketException e) { return e.SocketErrorCode == SocketError.ConnectionRefused && !Locked(source); }
        return false;
    }
    public static int Main(string[] args)
    {
        try { return Run(args); }
        catch (Exception e) { Console.Error.WriteLine(e); return 1; }
    }
    static int Run(string[] args)
    {
        if (args[0] == "probe-or-poster")
        {
            if (File.Exists(typeof(CrossVolumeMediaPartTests).Assembly.Location + ".no-cover"))
            { Console.WriteLine("{\"playable\":true,\"durationMs\":4000,\"width\":640,\"height\":360}"); return 0; }
            Thread.Sleep(15000);
            return 1;
        }
        string worker = args[0], work = args[1], video = args[2], audio = args[3], large = args[4];
        string root = Path.Combine(work, "requests");
        using (var hint = new ManualResetEvent(true))
        {
            int ignored;
            var clock = Stopwatch.StartNew();
            var status = MediaWorker.Probe(typeof(CrossVolumeMediaPartTests).Assembly.Location, video, "mp4", "video",
                () => true, new Dictionary<string,object>(), new WaitHandle[] { hint }, out ignored, Path.Combine(work, "unused.jpg"));
            Check(status == "timeout" && clock.ElapsedMilliseconds < 5000, "persistent change hints cannot keep a wedged probe alive");
        }
        Check(Path.GetPathRoot(root) != Path.GetPathRoot(video), "fixtures and staging are on different volumes");
        foreach (string input in new[] { video, large, audio })
        {
            bool isVideo = input != audio;
            bool preparing = false;
            Uri url;
            using (var r = PreviewRequest.Stage(input, root, worker, begin: x => preparing = true, sessionParts:true))
            {
                var first = Read(r.RequestPath);
                string dir = Path.GetDirectoryName(r.RequestPath);
                Check(preparing && Object.Equals(first["playbackPending"], true) &&
                    Object.Equals(((Dictionary<string,object>)first["sessionParts"])["kind"], "media") &&
                    !((Dictionary<string,object>)first["media"]).ContainsKey("asset") && NoCopy(dir) &&
                    (!isVideo || File.Exists(Path.Combine(dir, "media-cover.jpg"))),
                    Path.GetFileName(input) + ": validated first surface without copying");
                File.WriteAllText(Path.Combine(dir, "ready"), "");
                Post(r, 1, 1);
                Check(Object.Equals(Reply(dir, "part-media-playback", 1)["status"], "failed"), "out of range index cannot authorize playback");
                url = Playback(r, dir);
                long length = new FileInfo(input).Length;
                var head = Get(url, "bytes=0-0", "HEAD");
                Check(head.Status == 200 && head.Headers["Content-Length"] == length.ToString(CultureInfo.InvariantCulture) &&
                    head.Headers["Content-Type"] == (isVideo ? "video/mp4" : "audio/wav") &&
                    head.Headers["Accept-Ranges"] == "bytes" && head.Body.Length == 0, "HEAD returns metadata without media bytes");
                Check(ExactRange(Get(url, "bytes=0-63"), input, 0, 64) &&
                    ExactRange(Get(url, "bytes=-41"), input, length - 41, 41) &&
                    ExactRange(Get(url, "bytes=" + (length - 73) + "-"), input, length - 73, 73), "closed, suffix and open-ended ranges match");
                var beyond = Get(url, "bytes=" + length + "-");
                Check(beyond.Status == 416 && beyond.Headers["Content-Range"] == "bytes */" + length, "unsatisfiable range returns 416 and total length");
                Check(Get(url, path: "/flashpeek-media/" + new string('0', 64) + "/media.mp4").Status == 404 &&
                    Get(url, path: url.AbsolutePath + "?file=secret").Status == 404 &&
                    Get(url, authority: "example.invalid:" + url.Port).Status >= 400, "token, route and authority are exact");
                Check(Locked(input) != isVideo && NoCopy(dir),
                    "video allows an idle writer, audio retains its existing read lease; neither copies the original");
                if (input == video)
                {
                    var full = Get(url);
                    Check(full.Status == 200 && full.Body.SequenceEqual(File.ReadAllBytes(input)), "GET without Range returns the original bytes");
                }
                if (isVideo)
                {
                    int position = input == large ? 10500 : 1000;
                    File.WriteAllText(Path.Combine(dir, "video-frame.json"), Json.Serialize(new { revision = 1, positionMs = position }));
                    var frame = Reply(dir, "video-frame", 1, () => r.CheckContentActions(() => true));
                    Check(Object.Equals(frame["status"], "ok") && Object.Equals(frame["positionMs"], position) &&
                        File.Exists(Path.Combine(dir, (string)frame["asset"])),
                        "precise frame extraction works from the pinned original, including 4K");
                }
                if (input == large)
                {
                    using (var stalled = Open(url, "GET", "bytes=0-"))
                    {
                        Check(stalled.GetStream().ReadByte() == 'H', "a long response is active");
                        var tail = Task.Factory.StartNew(() => Get(url, "bytes=-57"));
                        var seek = Task.Factory.StartNew(() => Get(url, "bytes=8388608-8388647"));
                        Check(Task.WaitAll(new Task[] { tail, seek }, 3000) &&
                            ExactRange(tail.Result, input, length - 57, 57) &&
                            ExactRange(seek.Result, input, 8388608, 40), "tail and seek proceed during a stalled connection");
                        stalled.Client.LingerState = new LingerOption(true, 0);
                    }
                    Check(ExactRange(Get(url, "bytes=1048576-1048639"), input, 1048576, 64), "aborting an old seek does not poison the session");
                    using (var stalled = Open(url, "GET", null))
                    {
                        Check(stalled.GetStream().ReadByte() == 'H', "cancellation has an active client");
                        Post(r, 3, -1);
                        Check(Released(url, input), "cancel closes active connections, listener and original lease");
                    }
                    Post(r, 4, 0);
                    Check(Object.Equals(Reply(dir, "part-media-playback", 4)["status"], "failed"), "cancel is terminal for the pinned version");
                }
            }
            Check(Released(url, input) && Clean(root), "closing retires listener, original lock and session files");
        }

        using (var r = PreviewRequest.Stage(video, root, worker))
        {
            var data = Read(r.RequestPath);
            string alias = Path.Combine(Path.GetDirectoryName(r.RequestPath), "media.mp4");
            PreviewEdit.Version v;
            using (var s = File.OpenRead(alias))
                Check(data.ContainsKey("media") && !data.ContainsKey("playbackPending") && !data.ContainsKey("sessionParts") &&
                    PreviewEdit.IsLocalHandle(s, alias, out v) && v.Links == 1, "legacy cross-volume snapshot remains compatible");
        }
        string local = Path.Combine(work, "same.mp4"), moved = Path.Combine(work, "moved.mp4");
        File.Copy(large, local);
        using (var cache = new PreviewImages())
        {
            using (var cold = PreviewRequest.Stage(local, root, worker, cache: cache, sessionParts: true))
            {
                string dir = Path.GetDirectoryName(cold.RequestPath);
                Check(Object.Equals(Read(cold.RequestPath)["playbackPending"], true) &&
                    File.Exists(Path.Combine(dir,"media-cover.jpg")) && NoCopy(dir), "cold 4K same-volume preview stages only a cover");
            }
            using (var hot = PreviewRequest.Stage(local, root, worker, cache: cache, sessionParts: true,
                begin: r => { throw new Exception("warm probe unexpectedly started"); }))
            {
                string dir = Path.GetDirectoryName(hot.RequestPath);
                Check(Object.Equals(Read(hot.RequestPath)["playbackPending"], true) &&
                    File.Exists(Path.Combine(dir,"media-cover.jpg")) && NoCopy(dir), "warm 4K preview reuses both probe and cover without worker");
                File.WriteAllText(Path.Combine(dir, "ready"), "");
                var url = Playback(hot, dir);
                Check(ExactRange(Get(url, "bytes=0-63"), local, 0, 64), "same-volume HTTP serves the validated original");
                using (var writing = new FileStream(local, FileMode.Open, FileAccess.Write, FileShare.ReadWrite | FileShare.Delete))
                    Check(Get(url, "bytes=0-63").Status == 409, "an open writer cannot race a range response");
                File.Move(local, moved);
                File.Copy(video, local);
                File.Delete(moved);
                var response = Get(url, "bytes=0-63");
                Check(response.Status == 409 || (response.Status == 206 && ExactRange(response, large, 0, 64)),
                    "renaming, replacing and deleting the source cannot redirect an existing stream");
                File.WriteAllText(Path.Combine(dir, "video-frame.json"), Json.Serialize(new { revision = 1, positionMs = 1000 }));
                var frame = Reply(dir, "video-frame", 1, () => hot.CheckContentActions(() => true));
                Check(!Object.Equals(frame["status"], "ok"), "a lazy frame worker cannot decode the replacement path");
            }
            using (var replaced = PreviewRequest.Stage(local, root, worker + ".missing", cache: cache, sessionParts: true))
                Check(!Read(replaced.RequestPath).ContainsKey("media"), "a replacement at the same path misses the cached probe");
        }
        using (var r = PreviewRequest.Stage(video, root, worker, sessionParts:true))
        {
            string dir = Path.GetDirectoryName(r.RequestPath);
            File.WriteAllText(Path.Combine(dir, "ready"), "");
            Post(r, 1, -1);
            Check(!Locked(video), "cancel before authorization releases the pending original");
            Post(r, 2, 0);
            Check(Object.Equals(Reply(dir, "part-media-playback", 2)["status"], "failed") && NoCopy(dir), "late requests cannot revive a cancelled stream");
        }
        string fakeWorker = typeof(CrossVolumeMediaPartTests).Assembly.Location, flag = fakeWorker + ".no-cover";
        File.WriteAllText(flag, "");
        try
        {
            using (var cache = new PreviewImages())
            {
                using (var r = PreviewRequest.Stage(video, root, fakeWorker, cache: cache, sessionParts: true))
                {
                    string dir = Path.GetDirectoryName(r.RequestPath);
                    var data = Read(r.RequestPath);
                    Check(Object.Equals(data["playbackPending"], true) &&
                        !((Dictionary<string,object>)data["media"]).ContainsKey("cover"), "no-cover video still offers streaming");
                    File.WriteAllText(Path.Combine(dir, "ready"), "");
                    Check(ExactRange(Get(Playback(r, dir), "bytes=0-63"), video, 0, 64) && NoCopy(dir),
                        "no-cover fallback never copies the video");
                }
                using (var hot = PreviewRequest.Stage(video, root, fakeWorker + ".missing", cache: cache, sessionParts: true))
                    Check(Object.Equals(Read(hot.RequestPath)["playbackPending"], true), "a validated probe is reusable even without a cover");
            }
        }
        finally { File.Delete(flag); }
        return 0;
    }
    static bool NoCopy(string dir)
    {
        return !Directory.EnumerateFiles(dir, "media.*").Any() && !File.Exists(Path.Combine(dir, "media-playback.copy"));
    }
    static bool Clean(string root)
    {
        return !Directory.EnumerateFiles(root, "*", SearchOption.AllDirectories).Any() &&
            Directory.EnumerateDirectories(root).All(p => Path.GetFileName(p) == PreviewRequest.LeaseDirectoryName);
    }
}
