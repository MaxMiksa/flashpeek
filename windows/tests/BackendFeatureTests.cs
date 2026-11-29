using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text;
using System.Web.Script.Serialization;

internal static partial class RequestTests
{
    private static Dictionary<string, object> ObjectAt(Dictionary<string, object> obj, string name)
    { return (Dictionary<string, object>)obj[name]; }

    private static Dictionary<string, object> At(ArrayList items, int index)
    { return (Dictionary<string, object>)items[index]; }

    private static Dictionary<string, object> Chunk(PreviewRequest request, int revision, string action, long? offset = null)
    {
        WriteSessionFile(request, "text-chunk.json", "{\"revision\":" + revision + ",\"action\":\"" + action + "\"" +
            (offset.HasValue ? ",\"offset\":" + offset : "") + "}");
        request.CheckTextChunk(() => true);
        return ReadSessionFile(request, "text-chunk-result.json");
    }

    private static void CheckTextChunks(string fixture, string root)
    {
        string path = Path.Combine(fixture, "page.log");
        int limit = PreviewEdit.TextLimit;
        foreach (var codec in new Encoding[] { new UTF8Encoding(false), new UnicodeEncoding(false, true),
            new UnicodeEncoding(true, true), Encoding.GetEncoding(54936) })
        {
            string marker = codec.CodePage == 54936 ? "中文" : "";
            string prefix = marker + new string('x',
                (limit - codec.GetPreamble().Length - codec.GetByteCount(marker)) / codec.GetByteCount("x") - 1);
            string text = prefix + "😀终" + new string('中', limit / 2) + "\r\nlast 行😀";
            File.WriteAllText(path, text, codec);
            using (var request = PreviewRequest.Stage(path, root))
            {
                var data = ReadSessionFile(request, "request.previewreq");
                var range = ObjectAt(data, "textPaging");
                int end = (int)range["chunkEnd"];
                Require((int)range["chunkStart"] == 0 && end < limit && end >= limit - 3 &&
                    (bool)range["hasNext"] && (string)range["mode"] == "head" && (bool)data["truncated"],
                    "large encoded text keeps its head and reports the actual byte boundary (" + codec.WebName + ")");
                WriteSessionFile(request, "ready", "");
                var next = Chunk(request, 1, "next");
                Require((string)next["status"] == "ok" && (int)ObjectAt(next, "textPaging")["chunkStart"] == end &&
                    ((string)next["body"]).StartsWith("😀终", StringComparison.Ordinal),
                    "next starts at the first complete character after the head (" + codec.WebName + ")");
                var previous = Chunk(request, 2, "prev");
                Require((int)ObjectAt(previous, "textPaging")["chunkEnd"] == end, "previous is contiguous");
                var tail = Chunk(request, 3, "tail");
                range = ObjectAt(tail, "textPaging");
                Require((string)range["mode"] == "tail" && !(bool)range["hasNext"] && (bool)range["hasPrevious"] &&
                    (int)range["chunkEnd"] == new FileInfo(path).Length && ((string)tail["body"]).EndsWith("last 行😀", StringComparison.Ordinal),
                    "tail reaches EOF without cutting an encoded character");
                var offset = Chunk(request, 4, "next", end + 1);
                Require((int)ObjectAt(offset, "textPaging")["chunkStart"] == end + codec.GetByteCount("😀") &&
                    ((string)offset["body"]).StartsWith("终", StringComparison.Ordinal), "explicit offset aligns forward");
                Require((int)Chunk(request, 3, "head")["revision"] == 4, "stale text revisions are ignored");
                Require((string)Chunk(request, 5, "head")["body"] == (string)data["body"], "restoring head preserves the default projection");
                File.AppendAllText(path, "changed", codec);
                Require((string)Chunk(request, 6, "tail")["status"] == "changed", "file changes cannot mix text snapshots");
            }
        }
    }

    private static byte[] TinyJpeg()
    {
        using (var bitmap = new Bitmap(64, 40))
        using (var memory = new MemoryStream())
        {
            using (var dc = Graphics.FromImage(bitmap)) dc.Clear(Color.Orange);
            bitmap.Save(memory, ImageFormat.Jpeg);
            return memory.ToArray();
        }
    }

    private static void CheckRawAndFont(string fixture, string root, string worker)
    {
        var jpeg = TinyJpeg();
        foreach (string ext in "cr2 cr3 nef arw dng raf orf rw2".Split(' '))
        {
            string file = Path.Combine(fixture, "photo." + ext);
            using (var input = new BinaryWriter(File.Create(file)))
            {
                var head = new byte[96];
                byte[] magic = ext == "raf" ? Encoding.ASCII.GetBytes("FUJIFILMCCD-RAW ") : ext == "cr3" ?
                    Encoding.ASCII.GetBytes("\0\0\0\x18" + "ftypcrx ") :
                    ext == "orf" ? new byte[] { 73, 73, 82, 79 } : ext == "rw2" ? new byte[] { 73, 73, 85, 0 } :
                    new byte[] { 73, 73, 42, 0 };
                magic.CopyTo(head, 0);
                if (ext == "dng") head[4] = 96;
                if (ext == "cr3")
                {
                    const int offset = 40 * 1024 * 1024, end = 60 * 1024 * 1024;
                    input.Write(head, 0, 24);
                    WriteBoxHeader(input, offset - 24, "free");
                    input.BaseStream.Position = offset;
                    WriteBoxHeader(input, 24 + jpeg.Length, "uuid");
                    input.Write(new byte[] { 0xea,0xf4,0x2b,0x5e,0x1c,0x98,0x4b,0x88,0xb9,0xfb,0xb7,0xdc,0x40,0x6e,0x4d,0x16 });
                    input.Write(jpeg);
                    WriteBoxHeader(input, (int)(end - input.BaseStream.Position), "free");
                    input.BaseStream.SetLength(end);
                }
                else if (ext == "dng")
                {
                    const int offset = 40 * 1024 * 1024;
                    input.Write(head);
                    input.Write((ushort)2);
                    input.Write((ushort)513); input.Write((ushort)4); input.Write(1); input.Write(offset);
                    input.Write((ushort)514); input.Write((ushort)4); input.Write(1); input.Write(jpeg.Length);
                    input.Write(0);
                    input.BaseStream.Position = offset;
                    input.Write(jpeg);
                    input.BaseStream.SetLength(60 * 1024 * 1024);
                }
                else { input.Write(head); input.Write(jpeg); }
            }
            using (var request = PreviewRequest.Stage(file, root, worker))
            {
                var data = ReadSessionFile(request, "request.previewreq");
                Require(data.ContainsKey("image") && (int)data["imageWidth"] == 64 && (int)data["imageHeight"] == 40,
                    "safe embedded RAW preview: " + ext);
            }
        }
        string missing = Path.Combine(fixture, "missing.nef");
        File.WriteAllBytes(missing, new byte[128]);
        using (var request = PreviewRequest.Stage(missing, root, worker))
        {
            var data = ReadSessionFile(request, "request.previewreq");
            RequireNotice(data, "unsupported", "raw-preview-unavailable");
            Require(data.ContainsKey("noticeDetail"), "RAW diagnostic distinguishes missing previews from ordinary images");
        }

        string font = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.Fonts), "segoeui.ttf");
        string local = Path.Combine(fixture, "sample.ttf"), preference = Path.Combine(fixture, "preferences.json");
        File.Copy(font, local);
        foreach (string json in new[] { null, "{}", "{\"enableFontPreview\":false}", "{\"enableFontPreview\":\"true\"}", "{", "true" })
        {
            if (json != null) File.WriteAllText(preference, json);
            using (var request = PreviewRequest.Stage(local, root, worker, preferencesPath: preference))
            {
                var data = ReadSessionFile(request, "request.previewreq");
                RequireNotice(data, "unsupported", "font-preview-disabled");
                Require(data.ContainsKey("noticeDetail") && !data.ContainsKey("editable"), "font is opt-in and read-only");
            }
        }
        File.WriteAllText(preference, "{\"unrelated\":123,\"enableFontPreview\":true}", Encoding.UTF8);
        using (var request = PreviewRequest.Stage(local, root, worker, preferencesPath: preference))
        {
            var data = ReadSessionFile(request, "request.previewreq");
            var info = ObjectAt(data, "font");
            Require(((string)info["family"]).Contains("Segoe UI") && (int)info["weight"] == 400 &&
                (string)info["style"] == "normal" && info["hasCjk"] is bool && !data.ContainsKey("editable"),
                "private DirectWrite font exposes bounded metadata and specimen");
            using (var bitmap = new Bitmap(Path.Combine(root, (string)data["image"])))
            {
                int ink = 0;
                for (int y = 50; y < 230; y += 3)
                    for (int x = 36; x < bitmap.Width; x += 3)
                        if (bitmap.GetPixel(x, y).R < 200) ++ink;
                Require(ink > 100, "font specimen contains rasterized glyphs");
            }
        }
        File.WriteAllText(local, "not a font");
        using (var request = PreviewRequest.Stage(local, root, worker, preferencesPath: preference))
            RequireNotice(ReadSessionFile(request, "request.previewreq"), "failed", "font-preview-unavailable");
    }

    private static void WriteBoxHeader(BinaryWriter file, int length, string kind)
    {
        file.Write(new byte[] { (byte)(length >> 24), (byte)(length >> 16), (byte)(length >> 8), (byte)length });
        file.Write(Encoding.ASCII.GetBytes(kind));
    }

    private static void AddPart(ZipArchive zip, string name, string text)
    {
        using (var writer = new StreamWriter(zip.CreateEntry(name).Open())) writer.Write(text);
    }

    private static void CheckOfficeVisualsAndArchive(string fixture, string root, string worker)
    {
        const string officeRel = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
        const string rel = "http://schemas.openxmlformats.org/package/2006/relationships";
        const string a = "http://schemas.openxmlformats.org/drawingml/2006/main";
        const string w = "http://schemas.openxmlformats.org/wordprocessingml/2006/main";
        const string s = "http://schemas.openxmlformats.org/spreadsheetml/2006/main";
        const string p = "http://schemas.openxmlformats.org/presentationml/2006/main";
        string word = Path.Combine(fixture, "illustrated.docx"), excel = Path.Combine(fixture, "aligned.xlsx"),
            slides = Path.Combine(fixture, "slides.pptx"), pdf = Path.Combine(fixture, "entry.pdf");
        using (var zip = new ZipArchive(File.Create(word), ZipArchiveMode.Create))
        {
            AddPart(zip, "word/document.xml", "<w:document xmlns:w='" + w + "' xmlns:a='" + a + "' xmlns:r='" + officeRel +
                "'><w:body><w:p><w:r><w:t>Illustration</w:t><w:drawing><a:blip r:embed='local'/>" +
                "<a:blip r:embed='remote'/></w:drawing></w:r></w:p></w:body></w:document>");
            AddPart(zip, "word/_rels/document.xml.rels", "<Relationships xmlns='" + rel + "'>" +
                "<Relationship Id='local' Type='" + officeRel + "/image' Target='media/one.jpg'/>" +
                "<Relationship Id='remote' Type='" + officeRel + "/image' Target='https://example.invalid/image.jpg' TargetMode='External'/>" +
                "</Relationships>");
            using (var item = zip.CreateEntry("word/media/one.jpg").Open())
            {
                var jpeg = TinyJpeg();
                item.Write(jpeg, 0, jpeg.Length);
            }
        }
        using (var zip = new ZipArchive(File.Create(excel), ZipArchiveMode.Create))
        {
            AddPart(zip, "xl/workbook.xml", "<workbook xmlns='" + s + "' xmlns:r='" + officeRel +
                "'><sheets><sheet name='Data' r:id='a'/></sheets></workbook>");
            AddPart(zip, "xl/_rels/workbook.xml.rels", "<Relationships xmlns='" + rel + "'><Relationship Id='a' Type='" +
                officeRel + "/worksheet' Target='worksheets/a.xml'/></Relationships>");
            AddPart(zip, "xl/styles.xml", "<styleSheet xmlns='" + s + "'><fonts><font/><font><b/></font></fonts>" +
                "<cellXfs><xf fontId='0'/><xf fontId='1'><alignment horizontal='center'/></xf></cellXfs></styleSheet>");
            AddPart(zip, "xl/worksheets/a.xml", "<worksheet xmlns='" + s + "'><cols><col min='1' max='1' width='22.5'/></cols>" +
                "<sheetData><row r='1'><c r='A1' t='inlineStr' s='1'><is><t>Title</t></is></c>" +
                "<c r='B1' t='b'><v>1</v></c></row><row r='2'><c r='A2'><v>12</v></c><c r='B2'><v>99</v></c></row>" +
                "</sheetData><mergeCells><mergeCell ref='A2:B3'/></mergeCells></worksheet>");
        }
        using (var zip = new ZipArchive(File.Create(slides), ZipArchiveMode.Create))
        {
            AddPart(zip, "ppt/presentation.xml", "<p:presentation xmlns:p='" + p + "' xmlns:r='" + officeRel +
                "'><p:sldIdLst><p:sldId r:id='s'/></p:sldIdLst><p:sldSz cx='9144000' cy='5143500'/></p:presentation>");
            AddPart(zip, "ppt/_rels/presentation.xml.rels", "<Relationships xmlns='" + rel + "'><Relationship Id='s' Type='" +
                officeRel + "/slide' Target='slides/slide1.xml'/></Relationships>");
            AddPart(zip, "ppt/slides/_rels/slide1.xml.rels","<Relationships xmlns='"+rel+"'><Relationship Id='l' Type='"+
                officeRel+"/slideLayout' Target='../slideLayouts/layout.xml'/><Relationship Id='v' Type='"+officeRel+
                "/image' Target='../media/graphic.svg'/></Relationships>");
            AddPart(zip,"ppt/slideLayouts/layout.xml","<p:sldLayout xmlns:p='"+p+"' xmlns:a='"+a+
                "'><p:cSld><p:bg><p:bgPr><a:solidFill><a:schemeClr val='accent1'/></a:solidFill></p:bgPr></p:bg>"+
                "<p:spTree><p:sp><p:nvSpPr><p:nvPr><p:ph type='title'/></p:nvPr></p:nvSpPr><p:spPr><a:xfrm>"+
                "<a:off x='4572000' y='0'/><a:ext cx='4572000' cy='914400'/></a:xfrm></p:spPr></p:sp></p:spTree></p:cSld></p:sldLayout>");
            AddPart(zip,"ppt/theme/theme1.xml","<a:theme xmlns:a='"+a+"'><a:themeElements><a:clrScheme>"+
                "<a:accent1><a:srgbClr val='CCDDFF'/></a:accent1></a:clrScheme></a:themeElements></a:theme>");
            AddPart(zip,"ppt/media/graphic.svg","<svg xmlns='http://www.w3.org/2000/svg' viewBox='0 0 10 10' onload='untrusted()'>"+
                "<path fill='#006633' d='M0 0H10V10H0Z'/><image href='https://example.invalid/a'/>"+
                "<script><rect width='10' height='10' fill='red'/></script></svg>");
            AddPart(zip, "ppt/slides/slide1.xml", "<p:sld xmlns:p='" + p + "' xmlns:a='" + a +
                "'><p:cSld><p:spTree><p:sp><p:nvSpPr><p:nvPr><p:ph type='title'/></p:nvPr></p:nvSpPr>" +
                "<p:spPr><a:solidFill><a:srgbClr val='FF0000'/></a:solidFill></p:spPr><p:txBody><a:p><a:r><a:t>Overview &amp; Scope</a:t></a:r></a:p></p:txBody></p:sp>" +
                "<p:sp><p:txBody><a:p><a:r><a:t>First line</a:t></a:r></a:p></p:txBody></p:sp>"+
                "<p:pic><p:blipFill><a:blip xmlns:r='"+officeRel+"' r:embed='v'/></p:blipFill><p:spPr><a:xfrm>"+
                "<a:off x='8229600' y='0'/><a:ext cx='914400' cy='914400'/></a:xfrm></p:spPr></p:pic></p:spTree></p:cSld></p:sld>");
        }
        WritePdfObjects(pdf, new[] { "<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
            "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 110 100] /Contents 4 0 R >>", PdfStream("0 0 0 rg 0 0 20 20 re f") });
        using (var request = PreviewRequest.Stage(word, root, worker))
        {
            var data = ReadSessionFile(request, "request.previewreq");
            var images = (ArrayList)data["officeImages"];
            string asset = (string)At(images, 0)["asset"];
            Require(images.Count == 1 && File.Exists(Path.Combine(root, asset)) &&
                ((string)data["body"]).Contains("![Embedded image](../" + asset + ")") &&
                !((string)data["body"]).Contains("example.invalid"), "Word stages internal images only");
        }
        using (var request = PreviewRequest.Stage(excel, root, worker, language: "en"))
        {
            var data = ReadSessionFile(request, "request.previewreq");
            var sheet = At((ArrayList)data["officeSheets"], 0);
            var columns = (ArrayList)sheet["columns"];
            var cells = (ArrayList)sheet["cells"];
            var merge = At((ArrayList)sheet["merges"], 0);
            Require(Convert.ToDouble(At(columns, 0)["widthChars"]) == 22.5 &&
                (bool)At(cells, 0)["bold"] && (bool)At(cells, 0)["header"] && (string)At(cells, 0)["align"] == "center" &&
                (string)At(cells, 1)["type"] == "boolean" && (string)At(cells, 2)["align"] == "right" &&
                ((string)data["body"]).Contains("| Row | A | B |"), "Excel keeps Markdown and exposes bounded style hints");
            Require(cells.Count == 3 && (int)merge["row"] == 2 && (int)merge["column"] == 1 &&
                (int)merge["endRow"] == 3 && (int)merge["endColumn"] == 2 && !((string)data["body"]).Contains("99"),
                "Excel keeps merge geometry and clears covered cells");
        }
        using (var request = PreviewRequest.Stage(slides, root, worker))
        {
            var slide = At((ArrayList)ReadSessionFile(request, "request.previewreq")["officeSlides"], 0);
            using (var frame = new Bitmap(Path.Combine(root,(string)ObjectAt(slide,"frame")["asset"]))) {
                Require(frame.Width == 1024 && frame.Height == 576,"16:9 presentation frame");
                Require(frame.GetPixel(2,2).ToArgb()==Color.FromArgb(204,221,255).ToArgb(),"layout background uses theme color");
                Require(frame.GetPixel(600,98).ToArgb()==Color.Red.ToArgb(),"omitted title transform inherits layout bounds");
                Require(frame.GetPixel(1000,98).ToArgb()==Color.FromArgb(0,102,51).ToArgb(),"inert vector paints above prior shape");
            }
            Require((int)slide["index"] == 1 && (string)slide["title"] == "Overview & Scope" && (string)slide["snippet"] == "First line",
                "PowerPoint emits a plain-text, one-based slide outline");
        }
        // Exercise the real request/cache lifetime, not just XML parsing.
        if (Directory.Exists("test-data")) foreach (string deck in Directory.GetFiles("test-data","*.pptx"))
        using (var request = PreviewRequest.Stage(Path.GetFullPath(deck),root,worker)) {
            var pages = (ArrayList)ReadSessionFile(request,"request.previewreq")["officeSlides"];
            var match = System.Text.RegularExpressions.Regex.Match(deck,@"-(\d+)-slides\.pptx$");
            if (match.Success) Require(pages.Count == Int32.Parse(match.Groups[1].Value),"all fixture pages");
            foreach(Dictionary<string,object> page in pages) {
                Require(page.ContainsKey("frame"),deck + " frame " + page["index"]);
                var frame = ObjectAt(page,"frame");
                using (var bmp = new Bitmap(Path.Combine(root,(string)frame["asset"]))) {
                    Require(bmp.Width == (int)frame["width"] && bmp.Height == (int)frame["height"],"frame dimensions match PNG");
                    bool painted=false;
                    int corner=bmp.GetPixel(0,0).ToArgb();
                    for(int y=0;y<bmp.Height && !painted;y+=4)
                        for(int x=0;x<bmp.Width;x+=4) if(bmp.GetPixel(x,y).ToArgb()!=corner) {painted=true; break;}
                    Require(painted,"fixture slide has visible content: " + deck);
                }
            }
            Console.WriteLine(Path.GetFileName(deck) + ": " + pages.Count + " rendered slides");
        }
        CheckNestedArchive(fixture, root, worker, new[] { pdf, word, excel, slides },
            new[] { "pageCount", "officeImages", "officeSheets", "officeSlides" });
    }

    private static void CheckNestedArchive(string fixture, string root, string worker, string[] files, string[] fields)
    {
        string archive = Path.Combine(fixture, "nested-" + Guid.NewGuid().ToString("N") + ".zip"), previous = null;
        try
        {
            using (var zip = new ZipArchive(File.Create(archive), ZipArchiveMode.Create))
                foreach (var file in files)
                using (var input = File.OpenRead(file))
                using (var item = zip.CreateEntry("sub/" + Path.GetFileName(file)).Open()) input.CopyTo(item);
            using (var request = PreviewRequest.Stage(archive, root, worker))
            {
                for (int i = 0; i < files.Length; i++)
                {
                    var reply = ExtractEntry(request, i + 1, i);
                    Require((string)reply["status"] == "ok" && reply.ContainsKey("previewRequest"), "archive entry builds nested request");
                    string slot = Path.Combine(root, (string)reply["previewRequest"]);
                    var data = ReadRequestDirectory(slot);
                    Require((string)data["name"] == Path.GetFileName(files[i]) && data.ContainsKey(fields[i]) &&
                        !data.ContainsKey("navigable") && !data.ContainsKey("editable") && !(bool)data["openable"] &&
                        (previous == null || !Directory.Exists(previous)), "nested asset reuses a read-only preview and retires the old slot");
                    previous = slot;
                }
            }
            Require(previous == null || !Directory.Exists(previous), "parent archive closes its nested slot");
        }
        finally { File.Delete(archive); }
    }

    private static void CheckWindowRouting(string fixture, string root, string worker)
    {
        Require(PreviewCli.Parse(new[] { "--new-window", "item" }).NewWindow &&
            !PreviewCli.Parse(new[] { "--", "--new-window" }).NewWindow, "CLI recognizes independent windows without consuming literal paths");
        Reject(() => PreviewCli.Parse(new[] { "--neighbors", "--new-window", "item" }), "new-window is not a query option");
        string dir = Directory.CreateDirectory(Path.Combine(fixture, "routing")).FullName;
        string initial = Path.Combine(dir, "item1.txt"), adjacent = Path.Combine(dir, "item2.txt");
        File.WriteAllText(initial, "first");
        File.WriteAllText(adjacent, "second");
        using (var a = PreviewRequest.Stage(initial, root, worker))
        using (var b = PreviewRequest.Stage(initial, root, worker))
        {
            Require(a.RequestPath != b.RequestPath, "same original gets independent request slots");
            WriteSessionFile(a, "isolated", "1234");
            WriteSessionFile(a, "pinned", "1234");
            WriteSessionFile(a, "ready", "dismiss-v1");
            string id = OfferReplacement(a, worker, "navigate", "{\"revision\":1,\"direction\":\"next\"}", "ok");
            using (var next = AcceptReplacement(a, worker, id))
            {
                Require(next.IsolatedPid() == 1234 && b.IsolatedPid() == 0 &&
                    File.ReadAllText(Path.Combine(Path.GetDirectoryName(next.RequestPath), "pinned")) == "1234",
                    "navigation transfers pin and runner identity only within its own window");
                next.ResetRecycleLaunch();
                Require(next.ForceNewWindow && next.IsolatedPid() == 0 && a.IsolatedPid() == 1234,
                    "recycle preserves the isolation decision without reusing a stale PID");
            }
            id = OfferReplacement(a, worker, "navigate", "{\"revision\":2,\"direction\":\"next\"}", "ok");
            string replacement = Path.Combine(root, id);
            File.WriteAllText(Path.Combine(replacement, "recycle"), "1234");
            WriteSessionFile(a, "closed", "");
            Require(a.TakeRecyclingReplacement(() => false) == null, "a cancelled handoff cannot restart a window");
            using (var recycled = a.TakeRecyclingReplacement(() => true))
            {
                Require(recycled != null && recycled.RecyclePid() == 1234 && !a.AwaitingReplacement,
                    "transfer the requested snapshot even if the old renderer window closed");
                recycled.ResetRecycleLaunch();
                Require(recycled.ForceNewWindow && !recycled.Has("recycle") && File.Exists(recycled.RequestPath),
                    "the retry keeps the request but clears the previous process marker");
            }
        }
        string roaming = Path.Combine(fixture, "routing-appdata");
        string fakeRunner = Path.Combine(dir, "Preview.Runner.exe");
        File.Copy(typeof(RequestTests).Assembly.Location, fakeRunner);
        using (var fake = Process.Start(new ProcessStartInfo(fakeRunner, "--wait") {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardInput = true
        }))
        using (var request = PreviewRequest.Stage(initial, PreviewRequest.EnsureRoot(true, roaming)))
        {
            try
            {
                WriteSessionFile(request, "presented", "");
                WriteSessionFile(request, "pinned", fake.Id.ToString());
                Require(PreviewRequest.HasComparisonWindow(fakeRunner, roaming), "a live pinned runner forces isolation across entry points");
                string marker = Path.Combine(Path.GetDirectoryName(request.RequestPath), "pinned");
                File.SetLastWriteTimeUtc(marker, fake.StartTime.ToUniversalTime().AddSeconds(-2));
                Require(!PreviewRequest.HasComparisonWindow(fakeRunner, roaming), "a stale marker cannot bind to a reused PID");
                File.Delete(marker);
                WriteSessionFile(request, "isolated", fake.Id.ToString());
                Require(PreviewRequest.HasComparisonWindow(fakeRunner, roaming), "a running comparison cannot receive a default single-instance request");
            }
            finally { fake.StandardInput.Close(); Require(fake.WaitForExit(3000), "offline runner fixture exits"); }
        }
    }
}
