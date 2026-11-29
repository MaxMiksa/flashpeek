using System;
using System.Diagnostics;
using System.Globalization;
using System.Text;
using System.Drawing;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;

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
        while ((line = Console.ReadLine()) != null)
        {
            if (line.StartsWith("T"))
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

    public static int Main(string[] args)
    {
        if (args.Length == 3 && args[0] == "pdf-lease") return FakeLease(args[2]);
        string worker = args[0], work = args[1];
        string pdf = Path.Combine(work, "document.pdf"), root = Path.Combine(work, "requests");
        WriteFixture(pdf);
        Directory.CreateDirectory(root);
        using (var r = PreviewRequest.Stage(pdf, root, worker))
        {
            string d = Path.GetDirectoryName(r.RequestPath);
            Check((string)r.RequestPdfPart("pdf-page",2,() => true)["status"] == "failed", "no work before ready");
            File.WriteAllText(Path.Combine(d,"ready"), "");
            r.RetainPdfThumbnails(new[] {2,3});
            var tile = r.RequestPdfPart("pdf-thumbnail",2,() => true);
            Check((string)tile["status"] == "ok" && (int)tile["imageWidth"] <= 176 && (int)tile["imageHeight"] <= 208,
                "real Windows PDF renderer stages a small raster verified against the image bytes");
            var tile3 = r.RequestPdfPart("pdf-thumbnail",3,() => true);
            string tilePath = Path.Combine(root, (string)tile["image"]), tilePath3 = Path.Combine(root,(string)tile3["image"]);
            var body = r.RequestPdfPart("pdf-page",2,() => true);
            Check((string)body["status"] == "ok" && (int)body["imageHeight"] > 208 && (int)body["pageCount"] == 3 &&
                File.Exists(tilePath) && File.Exists(tilePath3), "foreground detail is full-sized and leaves visible tiles leased");
            r.CancelPdfPart("pdf-thumbnail");
            Check(File.Exists(tilePath), "work cancellation does not revoke a still-visible tile");
            r.RetainPdfThumbnails(new[] {3});
            Check(!File.Exists(tilePath) && File.Exists(tilePath3), "scroll retires only the offscreen tile");
            r.RetainPdfThumbnails(new int[0]);
            Check(!File.Exists(tilePath3) && File.Exists(Path.Combine(root,(string)body["image"])), "rail release retains foreground asset");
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
        return 0;
    }
}

