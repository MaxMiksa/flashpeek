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
        if (args.Length == 3) { RunWorkerFixture(args); return; }
        string fixtures = Path.Combine(Path.GetFullPath(args[0]), Guid.NewGuid().ToString("N"));
        string worker = Path.GetFullPath(args[1]);
        string root = Path.Combine(fixtures, "windows");
        Directory.CreateDirectory(fixtures);
        var md = Path.Combine(fixtures, "Markdown.md");
        var png = Path.Combine(fixtures, "image.png");
        var jpg = Path.Combine(fixtures, "image.jpg");
        var unknown = Path.Combine(fixtures, "document.bin");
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
            CheckCli(fixtures, md);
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
            CheckWorkerContract(fixtures, png);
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

                using (var bitmap = new Bitmap(2201, 1201, PixelFormat.Format24bppRgb))
                    bitmap.Save(large, ImageFormat.Png);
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
                    Require(starts == 1 && derivative.EndsWith(".jpg") && (int)data["width"] == 2201 &&
                        (int)data["imageWidth"] == 2048, "opaque worker PNG stages a JPEG after prelaunch");
                }
                using (PreviewRequest.Stage(large, root, cache: cache, begin: _ => starts++))
                {
                    var data = ReadRequest(root);
                    Require(starts == 1 && (string)data["image"] == derivative && (int)data["imageWidth"] == 2048,
                        "same file version skips the worker and retains dimensions and basename");
                }
                using (PreviewRequest.Stage(same, root, worker, cache: cache, begin: _ => starts++))
                    Require(starts == 2 && (string)ReadRequest(root)["image"] == derivative,
                        "different file identity decodes again but deduplicates the identical staged asset");
                File.SetLastWriteTimeUtc(large, File.GetLastWriteTimeUtc(large).AddSeconds(-10));
                using (PreviewRequest.Stage(large, root, worker, cache: cache, begin: _ => starts++))
                    Require(starts == 3, "a new write time invalidates the derivative");
                using (PreviewRequest.Stage(large, root, worker))
                    Require((string)ReadRequest(root)["image"] != derivative, "different sessions use independent keys");
            }
            Require(!Directory.EnumerateFileSystemEntries(root).Any(), "session close releases derivative leases");
            CheckExtendedMedia(fixtures, root, worker, png, jpg);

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
            using (var file = File.OpenWrite(png)) file.SetLength(MediaWorker.SourceByteLimit + 1L);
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

    private static void RunWorkerFixture(string[] args)
    {
        if (args[0] == "webp") { Thread.Sleep(5000); return; }
        File.Copy(args[1], args[2]);
        string suffix = args[0] == "bmp" ? ",\"format\":\"jpg\"" : "";
        Console.WriteLine("{\"width\":3,\"height\":2,\"imageWidth\":3,\"imageHeight\":2" + suffix + "}");
    }

    private static void CheckWorkerContract(string fixtures, string png)
    {
        string output = Path.Combine(fixtures, "worker.tmp"), exe = typeof(RequestTests).Assembly.Location, kind;
        var data = new Dictionary<string, object>();
        try
        {
            Require(MediaWorker.Prepare(exe, "png", png, output, () => true, data, out kind) == null &&
                kind == "png", "older worker JSON without format uses its original raster type");
            File.Delete(output);
            Require(MediaWorker.Prepare(exe, "bmp", png, output, () => true, data, out kind) == "invalid-image",
                "format claims must match the actual raster");
            File.Delete(output);
            using (var cancel = new ManualResetEvent(false))
            {
                var clock = Stopwatch.StartNew();
                string failure = MediaWorker.Prepare(exe, "webp", png, output, () => !cancel.WaitOne(0),
                    data, out kind, () => ThreadPool.QueueUserWorkItem(_ => {
                        Thread.Sleep(50);
                        cancel.Set();
                    }), new[] { cancel });
                Require(failure == "invalid-image" && clock.ElapsedMilliseconds < 1700,
                    "cancellation wakes the worker wait without reaching its timeout");
            }
        }
        finally { File.Delete(output); }
    }

    private static void CheckExtendedMedia(string fixtures, string root, string worker, string png, string jpg)
    {
        var media = Path.Combine(fixtures, "media");
        Directory.CreateDirectory(media);
        try
        {
            var webp = Path.Combine(media, "sample.webp");
            var bmp = Path.Combine(media, "sample.bmp");
            var gif = Path.Combine(media, "sample.gif");
            var ico = Path.Combine(media, "sample.ico");
            var tif = Path.Combine(media, "sample.tif");
            var tiff = Path.Combine(media, "sample.tiff");
            var jpeg = Path.Combine(media, "photo.jpeg");
            var pdf = Path.Combine(media, "document.pdf");
            File.WriteAllBytes(webp, Convert.FromBase64String("UklGRhwAAABXRUJQVlA4TA8AAAAvAkAAAAcQ/Y/+ByKi/wEA"));
            using (var bitmap = new Bitmap(3, 2, PixelFormat.Format24bppRgb))
            {
                bitmap.Save(bmp, ImageFormat.Bmp);
                bitmap.Save(gif, ImageFormat.Gif);
                bitmap.Save(tif, ImageFormat.Tiff);
            }
            File.Copy(tif, tiff);
            var iconFrame = File.ReadAllBytes(png);
            using (var icon = new BinaryWriter(File.Create(ico)))
            {
                icon.Write(new byte[] { 0, 0, 1, 0, 1, 0, 3, 2, 0, 0, 1, 0, 32, 0 });
                icon.Write(iconFrame.Length);
                icon.Write(22);
                icon.Write(iconFrame);
            }
            foreach (var image in new[] { webp, bmp, gif, ico, tif, tiff })
            {
                bool began = false;
                using (PreviewRequest.Stage(image, root, worker, begin: _ => { CheckPlaceholder(root); began = true; }))
                {
                    var data = ReadRequest(root);
                    Require(began && ((string)data["image"]).EndsWith(image == ico ? ".png" : ".jpg") &&
                        (int)data["width"] == 3 &&
                        (int)data["height"] == 2 && (int)data["imageWidth"] == 3 && !data.ContainsKey("pageCount"),
                        Path.GetExtension(image) + " stages a worker raster with the shared prelaunch protocol");
                }
            }
            using (var bitmap = new Bitmap(2600, 1800, PixelFormat.Format24bppRgb))
                bitmap.Save(bmp, ImageFormat.Bmp);
            Require(new FileInfo(bmp).Length > PreviewImages.ByteLimit, "large BMP exercises the independent source cap");
            using (PreviewRequest.Stage(bmp, root, worker))
            {
                var data = ReadRequest(root);
                Require((int)data["width"] == 2600 && (int)data["imageWidth"] <= 2048,
                    "a source beyond the staged byte cap still renders within the raster cap");
            }

            using (var bitmap = new Bitmap(6000, 4000)) bitmap.Save(jpeg, ImageFormat.Jpeg);
            using (PreviewRequest.Stage(jpeg, root, worker))
            {
                var data = ReadRequest(root);
                Require(((string)data["image"]).EndsWith(".jpg") && (int)data["width"] == 6000 &&
                    (int)data["height"] == 4000 && (int)data["imageWidth"] == 2048 && (int)data["imageHeight"] == 1365,
                    "24 MP JPEG is reduced without clamping its display dimensions");
            }
            var smallJpeg = File.ReadAllBytes(jpg);
            CheckExif(jpeg, smallJpeg, root, worker);
            using (var stream = File.Create(jpeg))
            {
                stream.Write(smallJpeg, 0, 2);
                var app = new byte[65537];
                app[0] = 0xff; app[1] = 0xef; app[2] = 0xff; app[3] = 0xff;
                stream.Write(app, 0, app.Length);
                stream.Write(app, 0, app.Length);
                stream.Write(smallJpeg, 2, smallJpeg.Length - 2);
            }
            using (PreviewRequest.Stage(jpeg, root, worker))
            {
                var data = ReadRequest(root);
                Require((int)data["imageWidth"] == 3 && (int)data["imageHeight"] == 2,
                    "JPEG with a frame beyond the header probe routes through the worker instead of direct copy");
            }

            WritePdf(pdf, 3375);
            bool pdfBegan = false;
            using (var cache = new PreviewImages())
            {
                string name;
                using (PreviewRequest.Stage(pdf, root, worker, cache: cache, begin: _ => {
                    CheckPlaceholder(root); pdfBegan = true;
                }))
                {
                    var data = ReadRequest(root);
                    name = (string)data["image"];
                    Require(pdfBegan && name.EndsWith(".png") && (int)data["pageCount"] == 2 &&
                        (int)data["width"] == 4500 && (int)data["height"] == 3000 &&
                        (int)data["imageWidth"] == 2048 && (int)data["imageHeight"] == 1365,
                        "first PDF page renders to a bounded PNG, retaining display DIPs and page count");
                }
                using (PreviewRequest.Stage(pdf, root, cache: cache))
                {
                    var data = ReadRequest(root);
                    Require((string)data["image"] == name && (int)data["pageCount"] == 2,
                        "cached PDF retains page count without launching a worker");
                }
                File.Copy(pdf, bmp, true);
                using (PreviewRequest.Stage(bmp, root, worker, cache: cache))
                    RequireNotice(ReadRequest(root), "failed", "invalid-image");
            }
            WritePdf(pdf, 9001);
            using (PreviewRequest.Stage(pdf, root, worker)) RequireNotice(ReadRequest(root), "limit", "too-many-pixels");
            File.WriteAllText(pdf, "%PDF-1.7\ninvalid document", Encoding.ASCII);
            pdfBegan = false;
            using (PreviewRequest.Stage(pdf, root, worker, begin: _ => { CheckPlaceholder(root); pdfBegan = true; }))
            {
                Require(pdfBegan, "corrupt PDF published a prelaunch placeholder");
                RequireNotice(ReadRequest(root), "failed", "invalid-pdf");
            }
            using (var stream = File.OpenWrite(pdf)) stream.SetLength(MediaWorker.SourceByteLimit + 1L);
            using (PreviewRequest.Stage(pdf, root, worker, begin: _ => Require(false, "oversize PDF prelaunched")))
                RequireNotice(ReadRequest(root), "limit", "too-large");
            Require(!Directory.EnumerateFileSystemEntries(root).Any(), "extended media leaves no staging files");
        }
        finally
        {
            foreach (var file in Directory.EnumerateFiles(media)) File.Delete(file);
            Directory.Delete(media);
        }
    }

    private static void CheckExif(string file, byte[] jpeg, string root, string worker)
    {
        foreach (bool little in new[] { true, false })
        foreach (int orientation in new[] { 0, 1, 6, 9 })
        {
            // 0 constructs an IFD0 without tag 274; 9 is not a valid orientation.
            var exif = new List<byte> { (byte)'E', (byte)'x', (byte)'i', (byte)'f', 0, 0 };
            Action<int, int> number = (value, size) => {
                for (int i = 0; i < size; i++)
                    exif.Add((byte)(value >> (8 * (little ? i : size - i - 1))));
            };
            exif.AddRange(little ? new byte[] { 0x49, 0x49 } : new byte[] { 0x4d, 0x4d });
            number(42, 2);
            number(8, 4);
            number(orientation == 0 ? 0 : 1, 2);
            if (orientation != 0)
            {
                number(274, 2); number(3, 2); number(1, 4);
                number(orientation, 2); number(0, 2);
            }
            number(0, 4);
            byte[] input = jpeg.Take(2).Concat(new byte[] { 0xff, 0xe1, 0, (byte)(exif.Count + 2) })
                .Concat(exif).Concat(jpeg.Skip(2)).ToArray();
            File.WriteAllBytes(file, input);
            bool began = false;
            using (PreviewRequest.Stage(file, root, worker, begin: _ => began = true))
            {
                var data = ReadRequest(root);
                Require(began == (orientation > 1), "only non-identity or invalid EXIF needs a worker");
                if (orientation <= 1)
                    Require(File.ReadAllBytes(Path.Combine(root, (string)data["image"])).SequenceEqual(input),
                        "IFD0 without Orientation or with Orientation=1 is staged byte-for-byte");
                else if (orientation == 6)
                    Require((int)data["width"] == 2 && (int)data["height"] == 3, "worker rotates EXIF 6");
            }
        }
    }

    private static void WritePdf(string file, int pageWidth)
    {
        var objects = new[] {
            "<< /Type /Catalog /Pages 2 0 R >>",
            "<< /Type /Pages /Count 2 /Kids [3 0 R 4 0 R] >>",
            "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 " + pageWidth + " 2250] /Resources << >> >>",
            "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] /Resources << >> >>"
        };
        var pdf = new StringBuilder("%PDF-1.4\n");
        var xref = new StringBuilder("xref\n0 5\n0000000000 65535 f \n");
        for (int i = 0; i < objects.Length; i++)
        {
            xref.Append(pdf.Length.ToString("D10")).Append(" 00000 n \n");
            pdf.Append(i + 1).Append(" 0 obj\n").Append(objects[i]).Append("\nendobj\n");
        }
        int startXref = pdf.Length;
        pdf.Append(xref).Append("trailer\n<< /Size 5 /Root 1 0 R >>\nstartxref\n").Append(startXref).Append("\n%%EOF\n");
        File.WriteAllText(file, pdf.ToString(), Encoding.ASCII);
    }

    private static Dictionary<string, object> ReadRequest(string root)
    {
        return ReadRequestDirectory(Directory.EnumerateDirectories(root).Single());
    }

    private static Dictionary<string, object> ReadRequestDirectory(string directory)
    {
        string file = Path.Combine(directory, "request.previewreq");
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
            new FileInfo(Path.Combine(dir, "request.previewreq")).Length == 0,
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
                retain = File.Open(Path.Combine(dir, "request.previewreq"), FileMode.Open, FileAccess.Read, FileShare.Read);
                if (loseFocus) current = false;
                else focused = false;
            }) == null && early != null && early.Has("cancelled") &&
                new FileInfo(Path.Combine(Directory.GetDirectories(root).Single(), "request.previewreq")).Length == 0,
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

    private static void CheckCli(string fixtures, string original)
    {
        var options = PreviewCli.Parse(new[] { "--read-only", "--path", original, "--wait", "--lang", "zh" });
        Require(options.ReadOnly && options.Wait && options.Target == original && options.Language == "zh", "CLI options");
        Require(PreviewCli.Parse(new[] { "--close" }).Command == "close" &&
            PreviewCli.Parse(new[] { "-v" }).Command == "version" && PreviewCli.Parse(new[] { "-h" }).Command == "help", "CLI actions");
        Require(PreviewCli.Parse(new[] { "--", "-file.txt" }).Target == "-file.txt", "CLI literal path");
        foreach (string[] args in new[] { new[] { "--not-a-flag" }, new[] { "--lang", "ja", original },
            new[] { "--lang" }, new[] { "--read-only" }, new[] { "--close", original },
            new[] { original, original }, new[] { original, "--wait", "--wait" } })
            Reject(() => PreviewCli.Parse(args), "invalid CLI arguments");
        string current = Directory.GetCurrentDirectory();
        try
        {
            Directory.SetCurrentDirectory(fixtures);
            Require(PreviewCli.LocalPath(@".\Markdown.md") == original && PreviewCli.LocalPath(original) == original, "relative and absolute CLI paths");
        }
        finally { Directory.SetCurrentDirectory(current); }
        foreach (string path in new[] { original + ":stream", @"\\server\share\file.txt", @"\\.\CON", "C:relative.txt",
            fixtures, Path.Combine(fixtures, "missing.txt") })
            Reject(() => PreviewCli.LocalPath(path), "invalid CLI target");

        string roaming = Path.Combine(fixtures, "appdata");
        string cli = PreviewRequest.EnsureRoot(cli: true, roaming: roaming);
        string windows = PreviewRequest.EnsureRoot(roaming: roaming);
        Require(cli == Path.Combine(roaming, "dev.preview.windows", "requests", "cli") &&
            windows == Path.Combine(Path.GetDirectoryName(cli), "windows"), "CLI staging isolation");
        string before = File.ReadAllText(original);
        using (var request = PreviewRequest.Stage(original, cli, readOnly: true, language: options.Language, strictAccess: true))
        {
            Require(ReadOnly(cli) && (bool)ReadRequest(cli)["zh"] && !Directory.EnumerateFileSystemEntries(windows).Any(), "CLI read-only Chinese request");
            string requestFolder = Path.GetDirectoryName(request.RequestPath);
            string save = Path.Combine(requestFolder, "save.json");
            File.WriteAllText(save, "{\"revision\":1,\"body\":\"must not write\"}");
            request.CheckSave();
            Require(File.ReadAllText(original) == before && !File.Exists(Path.Combine(requestFolder, "save-result.json")), "CLI read-only broker refuses writes");
        }
        using (PreviewRequest.Stage(original, cli, language: "en", strictAccess: true))
            Require(!(bool)ReadRequest(cli)["zh"] && !ReadOnly(cli), "CLI English retains shell edit rules");
        using (File.Open(original, FileMode.Open, FileAccess.ReadWrite, FileShare.None))
            Reject(() => PreviewRequest.Stage(original, cli, strictAccess: true), "CLI inaccessible target");
    }

    private static void Reject(Action action, string label)
    {
        try { action(); }
        catch (ArgumentException) { return; }
        catch (IOException) { return; }
        Require(false, label);
    }

    private static void Require(bool result, string description)
    {
        if (!result) throw new Exception(description);
    }
}
