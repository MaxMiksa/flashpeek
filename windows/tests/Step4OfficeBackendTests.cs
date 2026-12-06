using System;
using System.Collections;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;
using Map = System.Collections.Generic.Dictionary<string, object>;

// Offline broker fixture. No hotkey, Explorer, external Office or viewer process.
internal static class Step4OfficeBackendTests
{
    private const string Ns = "http://schemas.openxmlformats.org/";
    private const string Rel = Ns + "officeDocument/2006/relationships";
    private static string root, work, worker;
    private static readonly JavaScriptSerializer Json = new JavaScriptSerializer();
    private static void Check(bool ok, string reason)
    {
        if (!ok) throw new Exception(reason);
        Console.WriteLine("PASS " + reason);
    }
    private static Map Snapshot(PreviewRequest r) { return Json.Deserialize<Map>(File.ReadAllText(r.RequestPath)); }
    private static IList List(Map data, string key) { return (IList)data[key]; }
    private static Map Item(Map data, string key) { return (Map)List(data,key)[0]; }
    private static void Ready(PreviewRequest r) { File.WriteAllText(Path.Combine(Path.GetDirectoryName(r.RequestPath),"ready"),""); }
    private static PreviewRequest Open(string file, bool negotiate)
    {
        return PreviewRequest.Stage(file, root, worker, language:"en", sessionParts:negotiate);
    }
    private static Map Fetch(PreviewRequest r, string lane, int index)
    {
        object result = r.RequestOfficePart(lane,index,() => true);
        return result == null ? null : Json.Deserialize<Map>(Json.Serialize(result));
    }
    private static void Command(PreviewRequest r, string op, int index, int revision)
    {
        string dir = Path.GetDirectoryName(r.RequestPath);
        var data = new { session = Path.GetFileName(dir), generation = 1, operation = op, index, revision };
        File.WriteAllText(Path.Combine(dir, "part-" + op + ".json"), Json.Serialize(data));
        r.CheckContentActions(() => true);
    }
    private static void Slides(string repo)
    {
        string path = Path.Combine(work,"fixture.pptx");
        File.Copy(Directory.GetFiles(Path.Combine(repo,"test-data"), "*-2-slides.pptx").Single(),path);
        using (var r = Open(path,false))
        {
            var m = Snapshot(r);
            Check(!m.ContainsKey("sessionParts") && !m.ContainsKey("officeParts") && List(m,"officeSlides").Count == 2 &&
                ((Map)List(m,"officeSlides")[1]).ContainsKey("frame"), "v1 deck keeps both frames and requires no handshake");
        }
        using (var cache = new PreviewImages())
        {
            string first;
            bool began = false;
            using (var cold = PreviewRequest.Stage(path, root, worker, cache: cache, sessionParts: true,
                begin: r => began = r.Preparing && r.Has("preparing") && new FileInfo(r.RequestPath).Length == 0))
            {
                first = (string)((Map)Item(Snapshot(cold),"officeSlides")["frame"])["asset"];
                Check(began && first.EndsWith(".png"), "cold slide starts launcher before publishing a viewer-compatible frame");
            }
            using (var hot = PreviewRequest.Stage(path, root, worker, cache: cache, sessionParts: false,
                begin: r => { throw new Exception("warm slide should not prepare"); }))
                Check(first == (string)((Map)Item(Snapshot(hot),"officeSlides")["frame"])["asset"] &&
                    List(Snapshot(hot),"officeSlides").Count == 2, "warm frame is reused across v1 and negotiated entrances");
            File.SetLastWriteTimeUtc(path, DateTime.UtcNow.AddDays(-1));
            began = false;
            using (PreviewRequest.Stage(path, root, worker, cache: cache, sessionParts: true, begin: r => began = true))
                Check(began, "changed deck version does not reuse the first frame");
        }
        using (var r = Open(path,true))
        {
            var m = Snapshot(r);
            var dir = (Map)m["officeParts"];
            string first = (string)((Map)Item(m,"officeSlides")["frame"])["asset"];
            Check((string)((Map)m["sessionParts"])["kind"] == "office" && (int)dir["count"] == 2 &&
                List(dir,"names").Count == 2 && List(m,"officeSlides").Count == 1 &&
                Directory.GetFiles(root,"image-*").Length == 1 && !((string)m["body"]).Contains("Slide 2/2"),
                "deck first snapshot publishes outline and exactly one raster");
            Check(Fetch(r,"office-slide",2) == null, "no part work before ready");
            Ready(r);
            int ticks = 0;
            Check(r.RequestOfficePart("office-slide",2,() => ++ticks < 30) == null &&
                Directory.GetFiles(root,"image-*").Length == 1, "superseded PPTX projection never publishes new assets");
            Command(r,"office-slide",2,1);
            string receipt = Path.Combine(Path.GetDirectoryName(r.RequestPath),"part-office-slide-result.json");
            Check(SpinWait.SpinUntil(() => File.Exists(receipt),6000), "real session worker publishes scalar-index slide receipt");
            var value = (Map)Json.Deserialize<Map>(File.ReadAllText(receipt))["value"];
            var slide = Item((Map)value["assets"],"officeSlides");
            string next = (string)((Map)slide["frame"])["asset"];
            Check((int)slide["index"] == 2 && ((string)value["body"]).Contains("Slide 2/2") &&
                !(bool)value["more"] && File.Exists(Path.Combine(root,next)), "page two has an independently rendered body and frame");
            Command(r,"office-slide",-2,2);
            Check(SpinWait.SpinUntil(() => !File.Exists(Path.Combine(root,next)),3000) &&
                File.Exists(Path.Combine(root,first)), "offscreen release drops only the demanded frame");
            File.SetLastWriteTimeUtc(path,DateTime.UtcNow.AddDays(-3));
            Check(Fetch(r,"office-slide",2) == null, "changed source version cannot supply a later slide");
        }
    }

    private static void Add(ZipArchive zip, string path, string xml)
    {
        using (var writer = new StreamWriter(zip.CreateEntry(path).Open(),new UTF8Encoding(false))) writer.Write(xml);
    }
    private static string Links(string type, string a, string b)
    {
        return "<Relationships xmlns='" + Ns + "package/2006/relationships'><Relationship Id='a' Type='" +
            Rel + "/" + type + "' Target='" + a + "'/><Relationship Id='b' Type='" + Rel + "/" + type +
            "' Target='" + b + "'/></Relationships>";
    }
    private static void Sheets(string repo)
    {
        string path = Path.Combine(work,"book.xlsx"), start = "<worksheet xmlns='" + Ns + "spreadsheetml/2006/main'><sheetData>",
            end = "</sheetData></worksheet>";
        using (var zip = new ZipArchive(File.Create(path),ZipArchiveMode.Create))
        {
            Add(zip,"xl/workbook.xml","<workbook xmlns='" + Ns + "spreadsheetml/2006/main' xmlns:r='" + Rel +
                "'><sheets><sheet name='Alpha' r:id='a'/><sheet name='Beta' r:id='b'/></sheets></workbook>");
            Add(zip,"xl/_rels/workbook.xml.rels",Links("worksheet","worksheets/a.xml","worksheets/b.xml"));
            Add(zip,"xl/worksheets/a.xml",start +
                "<row r='1'><c><v>1111</v></c></row><row r='33'><c><v>3333</v></c></row>" + end);
            Add(zip,"xl/worksheets/b.xml",start + "<row><c><v>4444</v></c></row>" + end);
        }
        using (var r = Open(path,false))
        {
            string body = (string)Snapshot(r)["body"];
            Check(body.Contains("3333") && body.Contains("4444"), "v1 workbook keeps original row range and sheets");
        }
        using (var r = Open(path,true))
        {
            Ready(r);
            var m = Snapshot(r);
            string body = (string)m["body"];
            var dir = (Map)m["officeParts"];
            Check((bool)dir["more"] && (int)dir["count"] == 2 && (string)List(dir,"names")[1] == "Beta" &&
                body.Contains("1111") && !body.Contains("3333") && !body.Contains("4444"), "first worksheet window and workbook directory");
            var b = Fetch(r,"office-sheet",2);
            Check(((string)b["body"]).Contains("| 33 | 3333 |") && !(bool)b["more"] &&
                (int)Item(Item((Map)b["assets"],"officeSheets"),"cells")["row"] == 1, "window two preserves source row labels and viewport-relative hints");
            var sheet = Fetch(r,"office-sheet",1025);
            Check(((string)sheet["body"]).Contains("## Beta") && ((string)sheet["body"]).Contains("4444") &&
                Fetch(r,"office-sheet",1026) == null && Fetch(r,"office-doc",1) == null &&
                Fetch(r,"office-sheet",Int32.MaxValue) == null, "sheet stride, invalid windows, wrong lane and oversized indices");
        }
        // Corrupt just the deferred sheet's directory checksum. Its value must
        // never escape as a partial success when demanded.
        byte[] bytes = File.ReadAllBytes(path);
        int at = BitConverter.ToInt32(bytes,bytes.Length - 6);
        for (int i = 0; i < 3; ++i) at += 46 + BitConverter.ToUInt16(bytes,at + 28) +
            BitConverter.ToUInt16(bytes,at + 30) + BitConverter.ToUInt16(bytes,at + 32);
        bytes[at + 16] ^= 1;
        using (var r = Open(path,true))
        {
            Ready(r);
            var stamp = File.GetLastWriteTimeUtc(path);
            File.WriteAllBytes(path,bytes);
            File.SetLastWriteTimeUtc(path,stamp);
            Check(Fetch(r,"office-sheet",2) == null,
                "an in-place catalog change with a restored timestamp cannot mix workbook generations");
        }
        using (var r = Open(path,true))
        {
            Ready(r);
            Check(Snapshot(r).ContainsKey("officeParts") && Fetch(r,"office-sheet",1025) == null,
                "deferred worksheet is checksum-validated before returning a body");
        }
        string large = Directory.GetFiles(Path.Combine(repo,"test-data"),"*xlsx-03-large*.xlsx").Single();
        using (var r = Open(large,true))
        {
            Ready(r);
            var first = Snapshot(r);
            var part = Fetch(r,"office-sheet",5);
            Check((bool)((Map)first["officeParts"])["more"] && part != null &&
                ((string)part["body"]).Contains("| 129 |") && !((string)first["body"]).Contains("| 129 |"),
                "large workbook reads beyond v1's row 120 limit without projecting it into the snapshot");
        }
    }

    private static void Documents()
    {
        string path = Path.Combine(work,"pictures.docx");
        using (var zip = new ZipArchive(File.Create(path),ZipArchiveMode.Create))
        {
            string w = Ns + "wordprocessingml/2006/main";
            Add(zip,"word/document.xml","<w:document xmlns:w='" + w + "' xmlns:a='" + Ns + "drawingml/2006/main' xmlns:r='" +
                Rel + "'><w:body><w:p><w:r><w:t>Opening</w:t><w:drawing><a:blip r:embed='a'/>" +
                "<a:blip r:embed='b'/></w:drawing></w:r></w:p><w:p><w:r><w:t>Later</w:t></w:r></w:p></w:body></w:document>");
            Add(zip,"word/_rels/document.xml.rels",Links("image","media/a.png","media/b.png"));
            foreach (string name in new[] { "a", "b" })
                using (var bitmap = new Bitmap(20,20))
                using (var g = Graphics.FromImage(bitmap))
                using (var png = new MemoryStream())
                using (var target = zip.CreateEntry("word/media/" + name + ".png").Open())
                {
                    g.Clear(name == "a" ? Color.Blue : Color.Red);
                    bitmap.Save(png,ImageFormat.Png);
                    png.Position = 0;
                    png.CopyTo(target);
                }
        }
        using (var r = Open(path,false))
        {
            var m = Snapshot(r);
            Check(!m.ContainsKey("sessionParts") && List(m,"officeImages").Count == 2 &&
                ((string)m["body"]).Contains("Later"), "v1 Word snapshot keeps the complete body and checked images");
        }
        using (var r = Open(path,true))
        {
            Ready(r);
            var m = Snapshot(r);
            var first = (string)Item(m,"officeImages")["asset"];
            Check((int)((Map)m["officeParts"])["count"] == 2 && List(m,"officeImages").Count == 1 &&
                !((string)m["body"]).Contains("Later") && Directory.GetFiles(root,"image-*").Length == 1,
                "DOCX first chunk decodes only the visible drawing even with two in one paragraph");
            var next = Fetch(r,"office-doc",2);
            string image = (string)Item((Map)next["assets"],"officeImages")["asset"];
            Check(((string)next["body"]).Contains("Later") && ((string)next["body"]).Contains("../" + image) &&
                image != first && !(bool)next["more"], "DOCX follow-up carries its own body and checked image manifest");
            r.ReleaseOfficeAssets();
            Check(!File.Exists(Path.Combine(root,image)) && File.Exists(Path.Combine(root,first)), "DOCX leases do not invalidate snapshot images");
        }
        using (var zip = new ZipArchive(File.Open(path,FileMode.Open,FileAccess.ReadWrite),ZipArchiveMode.Update))
        {
            var entry = zip.GetEntry("word/document.xml");
            string xml;
            using (var reader = new StreamReader(entry.Open())) xml = reader.ReadToEnd();
            entry.Delete();
            Add(zip,"word/document.xml",xml.Replace("</w:body>",new string(' ',32768) + "</w:BAD>"));
        }
        using (var r = Open(path,true))
        {
            var m = Snapshot(r);
            Check(m.ContainsKey("notice") && !m.ContainsKey("body") && !m.ContainsKey("officeParts") &&
                Directory.GetFiles(root,"image-*").Length == 0,
                "invalid XML after a visible image rolls back the unpublished lease before showing a notice");
        }
    }

    public static int Main(string[] args)
    {
        worker = args[0]; work = args[1]; root = Directory.CreateDirectory(Path.Combine(work,"root")).FullName;
        Slides(args[2]); Sheets(args[2]); Documents();
        Check(!Directory.EnumerateFiles(root,"*",SearchOption.AllDirectories).Any() &&
            Directory.GetDirectories(root).All(p => Path.GetFileName(p) == PreviewRequest.LeaseDirectoryName),
            "close joins the worker and removes all staged outputs, markers and request directories");
        return 0;
    }
}
