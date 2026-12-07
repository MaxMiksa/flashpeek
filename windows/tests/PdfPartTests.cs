using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.Text;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using System.Web.Script.Serialization;

// Standalone offline suite: compiles against the real broker, never runs the hotkey or desktop runner.
internal static class PdfPartTests
{
    private static void Check(bool value, string description)
    {
        if (!value) throw new InvalidOperationException(description);
        Console.WriteLine("PASS " + description);
    }

    // A self-contained, ASCII-only vector fixture: each page can be distinguished
    // after rendering, even at thumbnail size. No workstation sample files needed.
    private static void WriteFixture(string path)
    {
        var pdf = new StringBuilder("%PDF-1.4\n");
        var objects = new System.Collections.Generic.List<string> {
            "<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Count 3 /Kids [4 0 R 6 0 R 8 0 R] >>",
            "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>"
        };
        for (int page = 1; page <= 3; page++)
        {
            string content = "0." + page + " 0.2 0.3 rg 0 0 480 640 re f BT /F1 32 Tf 25 300 Td (Page " + page + ") Tj ET";
            objects.Add("<< /Type /Page /Parent 2 0 R /MediaBox [0 0 480 640] /Resources << /Font << /F1 3 0 R >> >> /Contents " +
                (2 * page + 3) + " 0 R >>");
            objects.Add("<< /Length " + content.Length + " >>\nstream\n" + content + "\nendstream");
        }
        var xref = new StringBuilder("xref\n0 " + (objects.Count + 1) + "\n0000000000 65535 f \n");
        for (int i = 0; i < objects.Count; i++) {
            xref.Append(pdf.Length.ToString("D10",CultureInfo.InvariantCulture)).Append(" 00000 n \n");
            pdf.Append(i + 1).Append(" 0 obj\n").Append(objects[i]).Append("\nendobj\n");
        }
        int offset = pdf.Length;
        pdf.Append(xref).Append("trailer\n<< /Root 1 0 R /Size ").Append(objects.Count + 1)
            .Append(" >>\nstartxref\n").Append(offset).Append("\n%%EOF\n");
        File.WriteAllText(path,pdf.ToString(),Encoding.ASCII);
    }

    private static int FakeLease(string scratch)
    {
        string line;
        // Consume only the optional UTF-8 preamble at the start of the pipe.
        using (var input = new StreamReader(Console.OpenStandardInput(), new UTF8Encoding(true, true), false))
        while ((line = input.ReadLine()) != null)
        {
            if (line.Length == 0 || (line[0] != 'P' && line[0] != 'T')) return 1;
            if (line[0] == 'T')
            {
                File.WriteAllText(scratch + ".signal", Process.GetCurrentProcess().Id.ToString());
                File.Move(scratch + ".signal",scratch + ".started");
                Thread.Sleep(30000); // Only a real kill (not stale reply suppression) will preempt this.
            }
            else
            {
                using (var b = new Bitmap(3,4)) b.Save(scratch, System.Drawing.Imaging.ImageFormat.Png);
                Console.WriteLine("{\"format\":\"png\",\"width\":3,\"height\":4,\"imageWidth\":3,\"imageHeight\":4," +
                    "\"pageCount\":3,\"page\":" + line.Substring(1) + "}");
                Console.Out.Flush();
            }
        }
        return 0;
    }

    private static void Retain(PreviewRequest request, int revision, params int[] pages)
    {
        string dir = Path.GetDirectoryName(request.RequestPath);
        string command = Path.Combine(dir, "part-pdf-thumbnail.json");
        File.WriteAllText(command, new JavaScriptSerializer().Serialize(new {
            session = Path.GetFileName(dir), generation = 1, operation = "pdf-thumbnail", revision, index = -2, retain = pages
        }));
        request.CheckContentActions(() => true);
    }

    private static void CheckSharedCache(string root)
    {
        byte[] bytes = { 7, 23, 42 };
        var key = new PreviewImages.Key(default(PreviewEdit.Version), "shared");
        using (var cache = new PreviewImages())
        {
            Parallel.For(0, 64, i => {
                var data = new Dictionary<string, object> {
                    { "width", 1 }, { "height", 1 }, { "imageWidth", 1 }, { "imageHeight", 1 }
                };
                using (var image = cache.Stage(root, "png", bytes, null))
                {
                    cache.Remember(root, key, image, data);
                    using (var found = cache.Find(root, key, data))
                        if (found != null && (found.Name != image.Name ||
                            !File.ReadAllBytes(Path.Combine(root, found.Name)).SequenceEqual(bytes)))
                            throw new InvalidOperationException("a concurrent cache hit must retain the validated asset");
                }
                cache.ClearIdleCache();
            });
        }
        Check(!Directory.EnumerateFiles(root, "image-*").Any(),
            "concurrent staging, lookup, eviction and release leave no unleased assets");
    }

    private static void CheckChangedRetiredAsset(string root)
    {
        byte[] bytes = { 5, 13 };
        using (var cache = new PreviewImages(false, deferReclamation: true))
        using (var image = cache.Stage(root, "png", bytes, null))
        {
            string path = Path.Combine(root, image.Name);
            // Deny deletion but permit writing after the cache drops its pin.
            using (File.Open(path, FileMode.Open, FileAccess.Read, FileShare.ReadWrite))
            {
                image.Dispose();
                bool changed = SpinWait.SpinUntil(() => {
                    try
                    {
                        using (var writer = File.Open(path, FileMode.Open, FileAccess.Write, FileShare.ReadWrite))
                            writer.WriteByte(8);
                        return true;
                    }
                    catch (IOException) { return false; }
                }, 2000);
                bool rejected = false;
                try { using (cache.Stage(root, "png", bytes, null)) { } }
                catch (IOException) { rejected = true; }
                Check(changed && rejected && File.ReadAllBytes(path)[0] == 8,
                    "reclaim failure cannot bypass byte validation or overwrite a changed staged file");
            }
        }
        Check(!Directory.EnumerateFiles(root, "image-*").Any(), "cache close reclaims failed inactive assets once unoccupied");
    }

    public static int Main(string[] args)
    {
        if (args.Length == 3 && args[0] == "pdf-lease") return FakeLease(args[2]);
        string worker = args[0], work = args[1];
        string pdf = Path.Combine(work, "document.pdf"), root = Path.Combine(work, "requests");
        WriteFixture(pdf);
        Directory.CreateDirectory(root);
        using (var r = PreviewRequest.Stage(pdf, root, worker, sessionParts: true))
        {
            string d = Path.GetDirectoryName(r.RequestPath);
            Check((string)r.RequestPdfPart("pdf-page",2,() => true)["status"] == "failed", "no work before ready");
            File.WriteAllText(Path.Combine(d,"ready"), "");
            Retain(r, 1, 2, 3);
            var tile = r.RequestPdfPart("pdf-thumbnail",2,() => true);
            Check((string)tile["status"] == "ok" && ((string)tile["image"]).EndsWith(".jpg") &&
                (int)tile["imageWidth"] <= 176 && (int)tile["imageHeight"] <= 208,
                "real Windows PDF renderer stages a small JPEG verified against the image bytes");
            var tile3 = r.RequestPdfPart("pdf-thumbnail",3,() => true);
            string tilePath = Path.Combine(root, (string)tile["image"]), tilePath3 = Path.Combine(root,(string)tile3["image"]);
            var body = r.RequestPdfPart("pdf-page",2,() => true);
            Check((string)body["status"] == "ok" && (int)body["imageHeight"] > 208 && (int)body["pageCount"] == 3 &&
                File.Exists(tilePath) && File.Exists(tilePath3), "foreground detail is full-sized and leaves visible tiles leased");
            r.CancelPdfPart("pdf-thumbnail");
            Check(File.Exists(tilePath), "work cancellation does not revoke a still-visible tile");
            using (var reader = File.Open(tilePath, FileMode.Open, FileAccess.Read, FileShare.Read))
            {
                Retain(r, 2);
                Check(SpinWait.SpinUntil(() => !File.Exists(tilePath3), 2000) && File.Exists(tilePath),
                    "background reclamation skips a read-locked tile and reclaims other offscreen tiles");
                // Keep the handle open beyond the transient retry window.
                Thread.Sleep(250);
                Retain(r, 3, 2);
                var restored = r.RequestPdfPart("pdf-thumbnail", 2, () => true);
                Check((string)restored["status"] == "ok" && (string)restored["image"] == (string)tile["image"] &&
                    reader.Length == new FileInfo(tilePath).Length, "an occupied tile can be safely leased again after delete fails");
            }
            Check(File.Exists(tilePath), "reacquiring the tile keeps it staged after the original reader closes");
            Retain(r, 4);
            Check(SpinWait.SpinUntil(() => !File.Exists(tilePath), 2000) && File.Exists(Path.Combine(root,(string)body["image"])),
                "a second rail release reclaims the reused tile and retains the foreground asset");
            var text = r.RequestPdfPart("pdf-text",2,() => true);
            Check((string)text["status"] == "ok" && ((string)text["text"]).Length <= 16000, "on-demand bounded native text");
            Check((string)r.RequestPdfPart("pdf-page",13,() => true)["status"] == "invalid", "invalid page has no output");
            Check((string)r.RequestPdfPart("pdf-page",2,() => false)["status"] == "failed", "cancelled work is not started");
            Check(SpinWait.SpinUntil(() => {
                try { using (File.Open(pdf, FileMode.Open, FileAccess.ReadWrite, FileShare.None)) return true; }
                catch (IOException) { return false; }
            }, 2000), "idle document and device lease releases the source handle");
            File.SetLastWriteTimeUtc(pdf, DateTime.UtcNow.AddDays(-3));
            Check((string)r.RequestPdfPart("pdf-page",1,() => true)["status"] == "failed", "changed source version is refused");
        }
        Check(!Directory.EnumerateFiles(root,"*",SearchOption.AllDirectories).Any() &&
            Directory.EnumerateDirectories(root).All(p => Path.GetFileName(p) == PreviewRequest.LeaseDirectoryName), "dispose retires all staged assets and request markers");

        string copy = Path.Combine(work, "test-worker.exe");
        File.Copy(worker, copy);
        using (var r = PreviewRequest.Stage(pdf, root, copy))
        {
            string d = Path.GetDirectoryName(r.RequestPath);
            File.WriteAllText(Path.Combine(d,"ready"), "");
            File.Copy(typeof(PdfPartTests).Assembly.Location,copy,true);
            string mark = Path.Combine(d,"pdf-part-raster.tmp.started");
            var low = Task.Run(() => r.RequestPdfPart("pdf-thumbnail",3,() => true));
            Check(SpinWait.SpinUntil(() => File.Exists(mark),1500), "a blocking decoder has entered thumbnail work");
            using (var pid = Process.GetProcessById(Int32.Parse(File.ReadAllText(mark))))
            {
                var high = Task.Run(() => r.RequestPdfPart("pdf-page",2,() => true));
                Check(pid.WaitForExit(800), "preemption happens before the ordinary 1.8 second decoder deadline");
                Check((string)high.Result["status"] == "ok" && (string)low.Result["status"] == "failed" && pid.HasExited,
                    "foreground preempts the running decoder process, not just its publication");
            }
            File.Delete(mark);
        }
        Check(!Directory.EnumerateFiles(root,"*",SearchOption.AllDirectories).Any() &&
            Directory.EnumerateDirectories(root).All(p => Path.GetFileName(p) == PreviewRequest.LeaseDirectoryName), "preemption leaves no partial or leased assets");
        CheckSharedCache(root);
        CheckChangedRetiredAsset(root);
        return 0;
    }
}

