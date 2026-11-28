using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.Linq;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;

internal static class RequestTests
{
    public static void Main(string[] args)
    {
        if (args.Length == 1 && args[0] == "--wait") { Console.ReadLine(); return; }
        string fixtures = Path.Combine(Path.GetFullPath(args[0]), Guid.NewGuid().ToString("N"));
        string worker = Path.GetFullPath(args[1]);
        string root = Path.Combine(fixtures, "windows");
        Directory.CreateDirectory(fixtures);
        var md = Path.Combine(fixtures, "Markdown.md");
        var png = Path.Combine(fixtures, "image.png");
        var jpg = Path.Combine(fixtures, "image.jpg");
        var unknown = Path.Combine(fixtures, "document.pdf");
        var config = Path.Combine(fixtures, "config.toml");
        var script = Path.Combine(fixtures, "script.ps1");
        var env = Path.Combine(fixtures, ".env.toml");
        var alias = Path.Combine(fixtures, "linked.toml");
        var large = Path.Combine(fixtures, "large.png");
        var same = Path.Combine(fixtures, "same.png");
        var sameJpg = Path.Combine(fixtures, "same.jpg");
        var broken = Path.Combine(fixtures, "broken.mp4");
        try
        {
            File.WriteAllText(md, "# 中文 😀\r\n\r\nHello", Encoding.UTF8);
            using (var request = PreviewRequest.Stage(md, root))
            {
                var data = ReadRequest(root);
                Require((string)data["body"] == "# 中文 😀\n\nHello", "UTF-8, BOM, and line endings");
                Require(!(bool)data["openable"] && (bool)data["editable"] &&
                    !data.ContainsKey("saveMode") && !data.ContainsKey("path"), "autosave without exposing original path");
                Require(Save(request, root, 1, "# 已编辑 😀\n\nHello") == "saved", "first autosave");
                Require(File.ReadAllBytes(md).SequenceEqual(Encoding.UTF8.GetPreamble().Concat(
                    Encoding.UTF8.GetBytes("# 已编辑 😀\r\n\r\nHello"))), "preserves the BOM and CRLF on disk");
                Require(Save(request, root, 2, "# 又改了\n\nHello") == "saved", "updates the baseline after each save");
                File.WriteAllText(md, "External change", Encoding.UTF8);
                Require(Save(request, root, 3, "Uncommitted draft") == "conflict" &&
                    File.ReadAllText(md) == "External change", "does not overwrite changes on disk");
            }
            Require(!Directory.EnumerateFileSystemEntries(root).Any(), "cleans up a finished text request");

            CheckRecycle(root, md);

            File.WriteAllText(config, "mode = 'original'\n");
            using (var request = PreviewRequest.Stage(config, root))
            {
                Require((bool)ReadRequest(root)["editable"], "a complete TOML config can autosave");
                Require(Save(request, root, 1, "mode = 'changed'\n") == "saved" &&
                    File.ReadAllText(config) == "mode = 'changed'\n", "a TOML config writes back to its original");
                Require(Save(request, root, 2, new string('a', 8193)) == "limit", "write side independently bounds lines");
            }
            File.WriteAllText(script, "Write-Output 'example'\n");
            using (PreviewRequest.Stage(script, root))
            {
                var data = ReadRequest(root);
                Require((string)data["saveMode"] == "manual" && !data.ContainsKey("editable"), "scripts require Ctrl+S");
            }
            File.WriteAllText(env, "SECRET = 'example'\n");
            using (PreviewRequest.Stage(env, root))
                Require(ReadOnly(root), "actual environment variants stay read-only even with a config extension");
            Require(CreateHardLink(alias, config, IntPtr.Zero), "create a hard-link fixture");
            using (PreviewRequest.Stage(config, root))
                Require(ReadOnly(root), "hard-linked originals stay read-only");
            File.Delete(alias);
            File.SetAttributes(config, FileAttributes.ReadOnly);
            try
            {
                using (PreviewRequest.Stage(config, root)) Require(ReadOnly(root), "read-only originals stay read-only");
            }
            finally { File.SetAttributes(config, FileAttributes.Normal); }
            File.WriteAllText(config, "a = 1\r\nb = 2\n");
            using (PreviewRequest.Stage(config, root)) Require(ReadOnly(root), "mixed line endings stay read-only");

            File.WriteAllText(md, new string('a', 8191) + "😀" + new string('b', 160 * 1024));
            using (PreviewRequest.Stage(md, root))
            {
                var data = ReadRequest(root);
                Require((bool)data["truncated"] && !data.ContainsKey("editable") &&
                    ((string)data["body"]).Length == 8191, "truncated previews are read-only and keep UTF-16 pairs");
            }
            File.WriteAllBytes(md, new byte[] { 0xC0, 0x01 });
            using (PreviewRequest.Stage(md, root)) RequireNotice(ReadRequest(root), "failed", "invalid-text");
            File.WriteAllBytes(md, new byte[] { 0x41, 0x00, 0x42 });
            using (PreviewRequest.Stage(md, root)) RequireNotice(ReadRequest(root), "failed", "invalid-text");
            File.WriteAllText(unknown, "not a previewable format");
            using (PreviewRequest.Stage(unknown, root)) RequireNotice(ReadRequest(root), "unsupported", "unsupported-type");
            Require(PreviewRequest.Stage(fixtures, root) == null, "passes through non-file targets");

            using (var bitmap = new Bitmap(3, 2))
            {
                bitmap.Save(png, ImageFormat.Png);
                bitmap.Save(jpg, ImageFormat.Jpeg);
            }
            foreach (string file in new[] { png, jpg })
                using (PreviewRequest.Stage(file, root))
                {
                    var data = ReadRequest(root);
                    var image = (string)data["image"];
                    Require((int)data["width"] == 3 && (int)data["height"] == 2 &&
                        File.ReadAllBytes(Path.Combine(root, image)).SequenceEqual(File.ReadAllBytes(file)),
                        "stages the original bounded PNG/JPEG bytes with dimensions");
                }
            Require(!Directory.EnumerateFileSystemEntries(root).Any(), "cleans up finished image assets");

            using (var cache = new PreviewImages())
            {
                using (var first = PreviewRequest.Stage(jpg, root, cache: cache))
                {
                    string name = (string)ReadRequest(root)["image"];
                    string asset = Path.Combine(root, name);
                    Require(PreviewImages.NamePattern.IsMatch(name), "HMAC staging name has the protocol shape");
                    File.Copy(jpg, sameJpg);
                    using (var second = PreviewRequest.Stage(sameJpg, root, cache: cache))
                    {
                        Require(Directory.GetFiles(root).Single() == asset, "identical bytes use one staged asset");
                        first.Dispose();
                        Require(File.Exists(asset), "replacement retains the live image lease");
                        using (var notice = second.ImageFailure(() => true))
                        {
                            var failedPath = Directory.GetDirectories(root).Single(dir => ReadRequestDirectory(dir).ContainsKey("notice"));
                            RequireNotice(ReadRequestDirectory(failedPath), "failed", "invalid-image");
                        }
                    }
                    Require(!File.Exists(asset), "last direct-image release deletes the asset");
                }

                using (var bitmap = new Bitmap(2201, 1201)) bitmap.Save(large, ImageFormat.Png);
                File.Copy(large, same);
                string derivative;
                int starts = 0;
                using (var first = PreviewRequest.Stage(large, root, worker, cache: cache, begin: candidate => {
                    CheckPlaceholder(root);
                    starts++;
                }))
                {
                    var data = ReadRequest(root);
                    derivative = (string)data["image"];
                    Require(starts == 1 && (int)data["width"] == 2201 && (int)data["imageWidth"] == 2048,
                        "early launch sees a placeholder, then one complete derivative");
                }
                using (PreviewRequest.Stage(same, root, worker, cache: cache, begin: candidate => starts++))
                {
                    var data = ReadRequest(root);
                    Require(starts == 1 && (string)data["image"] == derivative && (int)data["imageWidth"] == 2048,
                        "identical content after close skips the worker and retains dimensions and basename");
                }
                using (PreviewRequest.Stage(large, root, worker))
                    Require((string)ReadRequest(root)["image"] != derivative, "different sessions use independent keys");
            }
            Require(!Directory.EnumerateFileSystemEntries(root).Any(), "session close releases derivative leases");

            File.WriteAllBytes(broken, new byte[16]);
            bool began = false;
            using (PreviewRequest.Stage(broken, root, worker, begin: candidate => { CheckPlaceholder(root); began = true; }))
            {
                Require(began && !File.Exists(Path.Combine(Directory.GetDirectories(root).Single(), "request.tmp")),
                    "failed prelaunch atomically replaces its placeholder");
                RequireNotice(ReadRequest(root), "failed", "media-failed");
            }
            CheckCancelled(large, root, worker, false);
            CheckCancelled(large, root, worker, true);

            var bytes = File.ReadAllBytes(png);
            var animationControl = new byte[] { 0, 0, 0, 8, 0x61, 0x63, 0x54, 0x4C, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0 };
            File.WriteAllBytes(png, bytes.Take(33).Concat(animationControl).Concat(bytes.Skip(33)).ToArray());
            using (PreviewRequest.Stage(png, root)) RequireNotice(ReadRequest(root), "unsupported", "unsupported-type");
            bytes[16] = 0x10;
            File.WriteAllBytes(png, bytes);
            using (PreviewRequest.Stage(png, root)) RequireNotice(ReadRequest(root), "limit", "too-many-pixels");
            using (var file = File.OpenWrite(png)) file.SetLength(PreviewImages.ByteLimit + 1);
            using (PreviewRequest.Stage(png, root)) RequireNotice(ReadRequest(root), "limit", "too-large");
            Console.WriteLine("Windows preview request tests passed.");
        }
        finally
        {
            foreach (string file in new[] { md, png, jpg, unknown, config, script, env, alias, large, same, sameJpg, broken })
                File.Delete(file);
            if (Directory.Exists(root) && !Directory.EnumerateFileSystemEntries(root).Any()) Directory.Delete(root);
            if (!Directory.EnumerateFileSystemEntries(fixtures).Any()) Directory.Delete(fixtures);
        }
    }

    private static Dictionary<string, object> ReadRequest(string root)
    {
        return ReadRequestDirectory(Directory.EnumerateDirectories(root).Single());
    }

    private static Dictionary<string, object> ReadRequestDirectory(string directory)
    {
        string file = Path.Combine(directory, "request.bcpreview");
        return new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(File.ReadAllText(file));
    }

    private static void RequireNotice(Dictionary<string, object> data, string kind, string code)
    {
        var notice = (Dictionary<string, object>)data["notice"];
        Require((string)notice["kind"] == kind && (string)notice["code"] == code &&
            data.ContainsKey("name") && data.ContainsKey("size") && data.ContainsKey("openable") && data.ContainsKey("zh") &&
            !data.ContainsKey("body") && !data.ContainsKey("image") && !data.ContainsKey("path") &&
            !data.ContainsKey("editable") && !data.ContainsKey("saveMode"), kind + " notice has only common fields and reason");
    }

    private static string CheckPlaceholder(string root)
    {
        string dir = Directory.GetDirectories(root).Single();
        Require(File.Exists(Path.Combine(dir, "preparing")) &&
            new FileInfo(Path.Combine(dir, "request.bcpreview")).Length == 0,
            "prelaunch sees only a placeholder");
        return dir;
    }

    private static void CheckCancelled(string file, string root, string worker, bool loseFocus)
    {
        FileStream retain = null;
        PreviewRequest early = null;
        bool current = true, focused = true;
        try
        {
            Require(PreviewRequest.Stage(file, root, worker, current: () => current, publish: () => focused, begin: candidate => {
                early = candidate;
                string dir = CheckPlaceholder(root);
                // Hold the first file so we can inspect the state before cleanup completes.
                retain = File.Open(Path.Combine(dir, "request.bcpreview"), FileMode.Open, FileAccess.Read, FileShare.Read);
                if (loseFocus) current = false;
                else focused = false;
            }) == null && early != null && early.Has("cancelled") &&
                new FileInfo(Path.Combine(Directory.GetDirectories(root).Single(), "request.bcpreview")).Length == 0,
                "abandonment writes cancelled before cleanup and publishes no payload");
        }
        finally
        {
            if (retain != null) retain.Dispose();
            if (early != null) early.Dispose();
        }
        Require(!Directory.EnumerateFileSystemEntries(root).Any(), "cancelled staging is removed");
    }

    private static void CheckRecycle(string root, string file)
    {
        using (var request = PreviewRequest.Stage(file, root))
        using (var worker = Process.Start(new ProcessStartInfo(typeof(RequestTests).Assembly.Location, "--wait") {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardInput = true
        }))
        {
            string marker = Path.Combine(Directory.GetDirectories(root).Single(), "recycle");
            File.WriteAllText(marker, "");
            using (var legacy = new RecycleWait(request.RecyclePid(), 0))
                Require(!legacy.Exited(159) && legacy.Exited(160), "empty recycle marker uses the legacy pause");
            File.WriteAllText(marker, "-1");
            Require(request.RecyclePid() == 0, "rejects a malformed recycle PID");
            File.WriteAllText(marker, worker.Id.ToString(System.Globalization.CultureInfo.InvariantCulture));
            Require(request.RecyclePid() == (uint)worker.Id, "reads the exiting runner's decimal PID");
            using (var waiting = new RecycleWait(request.RecyclePid(), 0))
            using (var newest = new AutoResetEvent(true))
            {
                Require(!waiting.Exited(160) && waiting.Remaining(1500) == 0 && !waiting.Exited(1500),
                    "a live PID does not signal exit at either deadline");
                Require(WaitHandle.WaitAny(new[] { waiting.ProcessExit, newest }, 0) == 1,
                    "a newer request can interrupt the recycle wait");
                worker.StandardInput.WriteLine();
                worker.StandardInput.Flush();
                Require(waiting.ProcessExit.WaitOne(1500) && waiting.Exited(200), "real process exit releases the handoff");
            }
        }
    }

    private static bool ReadOnly(string root)
    {
        var data = ReadRequest(root);
        return !data.ContainsKey("editable") && !data.ContainsKey("saveMode");
    }

    private static string Save(PreviewRequest request, string root, int revision, string body)
    {
        var dir = Directory.EnumerateDirectories(root).Single();
        var serializer = new JavaScriptSerializer();
        File.WriteAllText(Path.Combine(dir, "save.json"), serializer.Serialize(new { revision, body }));
        request.CheckSave();
        var response = serializer.Deserialize<Dictionary<string, object>>(File.ReadAllText(Path.Combine(dir, "save-result.json")));
        Require((int)response["revision"] == revision, "acknowledges the current revision");
        return (string)response["status"];
    }

    [System.Runtime.InteropServices.DllImport("kernel32.dll", CharSet = System.Runtime.InteropServices.CharSet.Unicode, SetLastError = true)]
    private static extern bool CreateHardLink(string link, string existing, IntPtr reserved);

    private static void Require(bool result, string description)
    {
        if (!result) throw new Exception(description);
    }
}
