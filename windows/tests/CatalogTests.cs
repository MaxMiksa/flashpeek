using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text;
using System.Web.Script.Serialization;

internal static class CatalogTests
{
    private const string W = "http://schemas.openxmlformats.org/wordprocessingml/2006/main";
    private const string S = "http://schemas.openxmlformats.org/spreadsheetml/2006/main";
    private const string P = "http://schemas.openxmlformats.org/presentationml/2006/main";
    private const string A = "http://schemas.openxmlformats.org/drawingml/2006/main";
    private const string R = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
    private const string Rel = "http://schemas.openxmlformats.org/package/2006/relationships";

    internal static void Run(string fixtures, string root)
    {
        string folder = Directory.CreateDirectory(Path.Combine(fixtures, "catalogs & documents")).FullName;
        try
        {
            CheckOffice(folder, root);
            CheckRar(folder, root);
            CheckSevenZip(folder, root);
            Console.WriteLine("Archive and Office preview request tests passed.");
        }
        finally
        {
            foreach (var path in Directory.GetFiles(folder)) File.Delete(path);
            Directory.Delete(folder);
        }
    }

    private static void CheckOffice(string folder, string root)
    {
        string word = Path.Combine(folder, "document.docx"), excel = Path.Combine(folder, "workbook.xlsx"),
            slides = Path.Combine(folder, "presentation.pptx"), damaged = Path.Combine(folder, "damaged.docx");
        string doc = "<w:document xmlns:w='" + W + "'><w:body>", close = "</w:body></w:document>";
        string heading = "<w:p><w:pPr><w:pStyle w:val='Heading2'/></w:pPr><w:r><w:t>Overview</w:t></w:r></w:p>";
        Package(word, "word/document.xml", doc + heading +
            Paragraph("A paragraph with 中文") + Paragraph("[click](https://example.invalid) &amp; &lt;script&gt;") +
            "<w:p><w:pPr><w:numPr><w:numId w:val='1'/></w:numPr></w:pPr><w:r><w:t>First item</w:t></w:r></w:p>" +
            "<w:tbl><w:tr><w:tc>" + Paragraph("Name") + "</w:tc><w:tc>" + Paragraph("Size") +
            "</w:tc></w:tr><w:tr><w:tc>" + Paragraph("Example | report") + "</w:tc><w:tc>" + Paragraph("42") +
            "</w:tc></w:tr></w:tbl>" + close);
        var original = File.ReadAllBytes(word);
        string body = OfficeBody(Stage(word, root, strict: false), false);
        Need(body.Contains("## Overview") && body.Contains("A paragraph with 中文") && body.Contains("- First item") &&
            body.Contains("| Name | Size |") && body.Contains(@"| Example \| report | 42 |") &&
            body.Contains(@"\[click\]") && body.Contains(@"\<script\>"), "Word projects headings, prose, lists, inert Markdown and tables");
        Need(OfficeBody(Stage(word, root), false) == body && File.ReadAllBytes(word).SequenceEqual(original),
            "Explorer and CLI staging agree without writing back");

        Package(damaged, "word/document.xml", doc + heading +
            String.Concat(Enumerable.Repeat(Paragraph(new string('测', 1500)), 80)) + close);
        body = OfficeBody(Stage(damaged, root), true);
        Need(body.StartsWith("## Overview") && Encoding.UTF8.GetByteCount(body) <= PreviewEdit.TextLimit,
            "Word output respects the existing UTF-8 byte budget");
        Package(damaged, "word/document.xml", doc + heading +
            "<w:unused>" + new string('A', 4 * 1024 * 1024) + "</w:unused>" + close);
        Need(OfficeBody(Stage(damaged, root), true) == "## Overview", "Office caps the actual decompressed bytes per part");

        string worksheet = "<worksheet xmlns='" + S + "'>", row = "<sheetData><row r='1'>";
        Package(excel,
            "xl/workbook.xml", "<workbook xmlns='" + S + "' xmlns:r='" + R + "'><sheets>" +
                "<sheet name='Budget' r:id='r9'/><sheet name='Notes' r:id='r2'/></sheets></workbook>",
            "xl/_rels/workbook.xml.rels", Relations("r9", "worksheet", "worksheets/sheet9.xml",
                "r2", "worksheet", "/xl/worksheets/sheet2.xml"),
            "xl/sharedStrings.xml", "<sst xmlns='" + S + "'><si><r><t>Shared </t></r><r><t>string</t></r>" +
                "<rPh sb='0' eb='1'><t>DO NOT SHOW</t></rPh></si></sst>",
            "xl/worksheets/sheet9.xml", worksheet + "<dimension ref='A1:BM121'/>" + row +
                "<c r='A1' t='s'><v>0</v></c><c r='B1' t='s'><v>0</v></c><c r='C1'><f>10+20</f><v>30</v></c>" +
                "<c r='AA1' t='inlineStr'><is><t>RIGHT</t></is></c>" +
                "<c r='BM1' t='inlineStr'><is><t>OUTSIDE COLUMN</t></is></c></row>" +
                "<row r='2'><c r='A2' t='s'><v>0</v></c><c r='C2'><v>20</v></c></row>" +
                "<row r='121'><c r='A121' t='inlineStr'><is><t>OUTSIDE ROW</t></is></c></row></sheetData>" +
                "<mergeCells count='1'><mergeCell ref='A1:B2'/></mergeCells></worksheet>",
            "xl/worksheets/sheet2.xml", worksheet + "<sheetData><row>" +
                "<c r='A2' t='inlineStr'><is><t>Second sheet</t></is></c>" +
                "<c r='B2' t='b'><v>1</v></c></row></sheetData></worksheet>");
        body = OfficeBody(Stage(excel, root, language: "zh"), true);
        Need(body.Contains("2 张工作表") && body.Contains("121 × 65 行 × 列") && body.Contains("已截断") &&
            body.IndexOf("## Budget", StringComparison.Ordinal) < body.IndexOf("## Notes", StringComparison.Ordinal) &&
            body.Contains("| 1 | Shared string |  | 30 |") && body.Contains("| 2 |  |  | 20 |") &&
            body.Contains("| 2 | Second sheet | TRUE |") && body.Contains("| RIGHT |") &&
            body.Split(new[] { "Shared string" }, StringSplitOptions.None).Length == 2 &&
            body.Split('\n').Count(line => line.StartsWith("| 行 | A |")) == 2 &&
            !body.Contains("OUTSIDE") && !body.Contains("DO NOT SHOW") && !body.Contains("10+20"),
            "Excel shows workbook order, rich shared strings, cached values and bounded grids");
        Package(excel,
            "xl/workbook.xml", "<workbook xmlns='" + S + "' xmlns:r='" + R + "'><sheets><sheet name='Remote' r:id='ext'/></sheets></workbook>",
            "xl/_rels/workbook.xml.rels", "<Relationships xmlns='" + Rel + "'><Relationship Id='ext' Type='" + R +
                "/worksheet' TargetMode='External' Target='https://example.invalid/sheet.xml'/></Relationships>");
        Notice(Stage(excel, root), "failed", "invalid-office");

        Package(slides,
            "ppt/presentation.xml", "<p:presentation xmlns:p='" + P + "' xmlns:r='" + R + "'><p:sldIdLst>" +
                "<p:sldId r:id='rId8'/><p:sldId r:id='rId2'/></p:sldIdLst></p:presentation>",
            "ppt/_rels/presentation.xml.rels", Relations("rId8", "slide", "slides/slide8.xml", "rId2", "slide", "slides/slide2.xml"),
            "ppt/slides/slide2.xml", Slide("Second page", "Second point"),
            "ppt/slides/slide8.xml", Slide("First page", "First point"));
        body = OfficeBody(Stage(slides, root), false);
        Need(body.StartsWith("## Slide 1/2 · First page") && body.Contains("- First point") &&
            body.Contains("## Slide 2/2 · Second page") && body.Contains("- Second point"),
            "PowerPoint follows presentation order and gives each slide its own title and points");

        File.WriteAllBytes(damaged, new byte[16]);
        Notice(Stage(damaged, root), "failed", "invalid-office");
        File.WriteAllBytes(damaged, new byte[] { 0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1, 0, 0, 0, 0 });
        Notice(Stage(damaged, root), "failed", "office-protected");
        foreach (string ext in new[] { "doc", "xls", "ppt" })
        {
            string legacy = Path.Combine(folder, "legacy." + ext);
            File.WriteAllBytes(legacy, new byte[16]);
            Notice(Stage(legacy, root), "unsupported", "office-legacy");
        }
        string secret = Path.Combine(folder, "private.txt");
        File.WriteAllText(secret, "LOCAL-SECRET");
        string dtd = "<!DOCTYPE document [<!ENTITY xxe SYSTEM '" + new Uri(secret).AbsoluteUri + "'>]>";
        Package(damaged, "word/document.xml", dtd + doc + Paragraph("&xxe;") + close);
        Notice(Stage(damaged, root), "failed", "invalid-office");
        Package(damaged, "word/document.xml", doc + heading);
        Notice(Stage(damaged, root), "failed", "invalid-office");
        Package(damaged, "word/document.xml", doc + heading + close);
        var zip = File.ReadAllBytes(damaged);
        int central = (int)BitConverter.ToUInt32(zip, zip.Length - 22 + 16);
        zip[central + 16] ^= 1;
        File.WriteAllBytes(damaged, zip);
        Notice(Stage(damaged, root), "failed", "invalid-office");
        zip[central + 16] ^= 1;
        zip[central + 8] |= 1;
        File.WriteAllBytes(damaged, zip);
        Notice(Stage(damaged, root), "failed", "office-protected");

        CheckOfficeWindows(folder, root);
    }

    // Exercise the two real first-window staging configurations, not just the
    // compatibility snapshot. External hosts are checked at the payload boundary.
    private static Dictionary<string, object> OfficeWindow(string path, string root, bool cli)
    {
        using (var request = PreviewRequest.Stage(path, root, language:"en", strictAccess:cli,
            cliActions:cli, sessionParts:true))
        {
            var data = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(File.ReadAllText(request.RequestPath));
            Need(!data.ContainsKey("editable") && !data.ContainsKey("saveMode"), "Office never stages a draft");
            return data;
        }
    }

    private static void CheckOfficeWindows(string folder, string root)
    {
        string word = Path.Combine(folder,"bounded.docx"), sheet = Path.Combine(folder,"bounded.xlsx"),
            deck = Path.Combine(folder,"bounded.pptx");
        string doc = "<w:document xmlns:w='" + W + "'><w:body>";
        Package(word, "word/document.xml", doc + Paragraph("Visible") +
            String.Concat(Enumerable.Repeat(Paragraph(new string('测',1500)),80)) + "</w:wrong></w:document>");
        Notice(Stage(word, root), "failed", "invalid-office"); // v1 used to stop checking XML once output filled.
        Package(word, "word/document.xml", doc + "<w:p><w:pPr><w:pStyle w:val='Unknown'/></w:pPr>" +
            "<w:r><w:rPr><w:rFonts w:ascii='AbsentFont'/></w:rPr><w:t>Visible</w:t></w:r></w:p>" +
            String.Concat(Enumerable.Repeat(Paragraph("Next"),11)) + Paragraph("Deferred") + "</w:body></w:document>",
            "word/settings.xml", "<w:settings xmlns:w='" + W + "'><w:documentProtection w:edit='readOnly' w:enforcement='1'/></w:settings>");
        Package(sheet, "xl/workbook.xml", "<workbook xmlns='" + S + "' xmlns:r='" + R +
            "'><sheets><sheet name='Wide' r:id='r1'/></sheets></workbook>",
            "xl/_rels/workbook.xml.rels", Relations("r1","worksheet","worksheets/a.xml"),
            "xl/styles.xml", "<styleSheet xmlns='" + S + "'><fonts><font><b/></font></fonts><cellXfs>" +
                "<xf fontId='0'/><xf fontId='missing'/></cellXfs></styleSheet>",
            "xl/worksheets/a.xml", "<worksheet xmlns='" + S + "'><sheetData><row><c s='bad'><v>12345</v></c>" +
                "<c s='1'><v>67890</v></c>" + String.Concat(Enumerable.Repeat("<c/>",8000)) + "</row>" +
                "<row r='1048576'><c><v>98765</v></c></row></sheetData><sheetProtection sheet='1'/></worksheet>");
        var entries = new List<string>();
        var ids = new StringBuilder();
        var rels = new List<string>();
        for (int i = 1; i <= 151; i++)
        {
            string id = "s" + i, target = "slides/" + id + ".xml";
            ids.Append("<p:sldId r:id='" + id + "'/>");
            rels.AddRange(new[] {id, "slide", target});
            entries.AddRange(new[] {"ppt/" + target, Slide("Title" + i,"Body" + i)});
        }
        entries.AddRange(new[] {"ppt/presentation.xml", "<p:presentation xmlns:p='" + P + "' xmlns:r='" + R +
            "'><p:sldIdLst>" + ids + "</p:sldIdLst></p:presentation>", "ppt/_rels/presentation.xml.rels", Relations(rels.ToArray())});
        Package(deck,entries.ToArray());
        foreach (bool cli in new[] {false,true})
        {
            var m = OfficeWindow(word,root,cli);
            Need(((string)m["body"]).StartsWith("Visible") && !((string)m["body"]).Contains("Deferred") &&
                (bool)((Dictionary<string,object>)m["officeParts"])["more"], "edit protection and missing style/font preserve first Word section");
            m = OfficeWindow(sheet,root,cli);
            var firstSheet = (Dictionary<string,object>)((System.Collections.IList)m["officeSheets"])[0];
            var hints = ((System.Collections.IEnumerable)firstSheet["cells"]).Cast<Dictionary<string,object>>().ToArray();
            Need((bool)m["truncated"] && (bool)((Dictionary<string,object>)m["officeParts"])["more"] &&
                ((string)m["body"]).Contains("12345") && !((string)m["body"]).Contains("98765") &&
                hints.Length == 2 && hints.All(h => !(bool)h["bold"]), "wide protected grid clips, remains pageable and ignores unresolved styles/fonts");
            m = OfficeWindow(deck,root,cli);
            Need((bool)m["truncated"] && (int)((Dictionary<string,object>)m["officeParts"])["count"] == 150 &&
                ((string)m["body"]).Contains("Slide 1/151") && ((System.Collections.IList)m["officeSlides"]).Count == 1,
                "151 slides publish one slide and a capped directory");
        }
        using (var zip = new ZipArchive(File.Open(sheet,FileMode.Open,FileAccess.ReadWrite),ZipArchiveMode.Update))
        {
            zip.GetEntry("xl/styles.xml").Delete();
            using (var writer = new StreamWriter(zip.CreateEntry("xl/styles.xml").Open()))
                writer.Write("<styleSheet xmlns='" + S + "'><fonts>");
        }
        Notice(Stage(sheet,root), "failed", "invalid-office");
        foreach (bool cli in new[] {false,true})
        {
            var m = OfficeWindow(sheet,root,cli);
            Need((string)((Dictionary<string,object>)m["notice"])["code"] == "invalid-office" &&
                !m.ContainsKey("body") && !m.ContainsKey("officeParts"), "malformed style XML is not a missing font");
        }
        foreach (string path in new[] {word,sheet,deck})
        {
            File.WriteAllBytes(path,new byte[] {0xd0,0xcf,0x11,0xe0,0xa1,0xb1,0x1a,0xe1});
            foreach (bool cli in new[] {false,true})
            {
                var m = OfficeWindow(path,root,cli);
                Need((string)((Dictionary<string,object>)m["notice"])["code"] == "office-protected" &&
                    !m.ContainsKey("body") && !m.ContainsKey("officeParts") && !m.ContainsKey("sessionParts"),
                    "compound wrapper never publishes content or a part capability");
            }
        }
    }

    private static void CheckRar(string folder, string root)
    {
        string rar = Path.Combine(folder, "archive.rar");
        using (var file = new BinaryWriter(File.Create(rar)))
        {
            file.Write(new byte[] { 0x52, 0x61, 0x72, 0x21, 0x1a, 7, 0 });
            Rar4Block(file, 0x73, 0, new byte[6]);
            Rar4File(file, Encoding.ASCII.GetBytes("data/"), 0xe0, 0, 0);
            Rar4File(file, new byte[] { (byte)'x', 0, 0x4e, 0x40, 0x2d, (byte)'.', (byte)'t' }, 0x204, 90, 3);
            Rar4Block(file, 0x7b, 0, new byte[0]);
        }
        var data = Overview(Stage(rar, root), "rar", 1, 1, 90, 3);
        var entries = Rows(data);
        Need((string)entries[0]["name"] == "data/" && (bool)entries[0]["directory"] &&
            (string)entries[1]["name"] == "中.t" && (bool)entries[1]["encrypted"] &&
            (int)entries[1]["size"] == 90 && (int)entries[1]["packed"] == 3, "RAR4 flags, sizes and Unicode delta name");

        byte[] rar5 = { 0x52, 0x61, 0x72, 0x21, 0x1a, 7, 1, 0 };
        using (var file = new BinaryWriter(File.Create(rar)))
        {
            file.Write(rar5);
            Rar5Block(file, new byte[] { 1, 0, 0 });
            Rar5File(file, "folder", 1, 0, 0, false);
            Rar5File(file, "../inert/数据.txt", 0, 120, 4, true);
            for (int i = 0; i < 499; ++i) Rar5File(file, "file-" + i, 0, 1, 0, false);
            Rar5Block(file, new byte[] { 5, 0, 0 });
        }
        data = Overview(Stage(rar, root), "rar", 500, 1, 619, 4);
        entries = Rows(data);
        Need(entries.Length == 500 && (bool)data["listLimited"] && !(bool)data["truncated"] &&
            (string)entries[1]["name"] == "../inert/数据.txt" && (bool)entries[1]["encrypted"], "RAR5 catalog and extra encryption record");
        Need(!File.Exists(Path.Combine(folder, "inert", "数据.txt")), "archive content was not extracted");
        string volume = Path.Combine(folder, "catalog-volume.rar");
        using (var file = new BinaryWriter(File.Create(volume)))
        {
            file.Write(new byte[] { 0x52, 0x61, 0x72, 0x21, 0x1a, 7, 0 });
            Rar4Block(file, 0x73, 1, new byte[6]); // Volume flag.
            for (int i = 0; i < 501; ++i)
                Rar4File(file, Encoding.ASCII.GetBytes("volume-" + i + ".txt"), 0, 0, 0);
            Rar4Block(file, 0x7b, 1, new byte[0]); // Next volume is not part of the snapshot.
        }
        using (var request = PreviewRequest.Stage(volume, root, sessionParts: true))
        {
            var snapshot = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(File.ReadAllText(request.RequestPath));
            var page = request.RequestArchivePage(2, () => true);
            Need(snapshot.ContainsKey("sessionParts") && !snapshot.ContainsKey("archiveEntry") &&
                page.entries.Count == 1 && !page.more && !page.entries[0].extractable && request.RequestArchivePage(3, () => true) == null,
                "archive paging lists only the current RAR volume and never authorizes its entries");
        }
        var invalid = File.ReadAllBytes(rar);
        invalid[8] ^= 1;
        File.WriteAllBytes(rar, invalid);
        Notice(Stage(rar, root), "failed", "invalid-archive");

        using (var file = new BinaryWriter(File.Create(rar)))
        {
            file.Write(rar5);
            Rar5Block(file, new byte[] { 4, 0, 0, 0, 15 }.Concat(new byte[16]).ToArray());
            file.Write(new byte[32]);
        }
        Notice(Stage(rar, root), "failed", "archive-encrypted");
        using (var file = new BinaryWriter(File.Create(rar)))
        {
            file.Write(rar5.Take(6).Concat(new byte[] { 0 }).ToArray());
            Rar4Block(file, 0x73, 0x80, new byte[6]);
            file.Write(new byte[32]);
        }
        Notice(Stage(rar, root), "failed", "archive-encrypted");
    }

    private static void CheckSevenZip(string folder, string root)
    {
        const string row = "-rw-r--r--  0 0      0           3 11月 28 18:00  report & notes.txt\r\n";
        const string directory = "drwxr-xr-x  0 0      0           0  1 Jan  2000 nested/\n";
        var parsed = PreviewSevenZip.ParseListing(directory + String.Concat(Enumerable.Repeat(row, 502)), () => true);
        Need(parsed.files == 502 && parsed.folders == 1 && parsed.bytes == 1506 && parsed.entries.Count == 500 &&
            parsed.listLimited && parsed.entries[1].name == " report & notes.txt", "7z parses bounded locale-sensitive verbose rows");
        bool rejected = false;
        try { PreviewSevenZip.ParseListing("not a catalog", () => true); }
        catch (InvalidDataException) { rejected = true; }
        Need(rejected, "7z rejects unexpected output");

        string archive = Path.Combine(folder, "windows tar & sample.7z");
        string nested = Directory.CreateDirectory(Path.Combine(folder, "source & data")).FullName;
        string file = Path.Combine(nested, " sample & notes.txt");
        try
        {
            File.WriteAllBytes(file, new byte[] { 1, 2, 3 });
            string tar = Path.Combine(Environment.SystemDirectory, "tar.exe");
            if (!File.Exists(tar))
            {
                // Syntactically valid empty start header exercises the no-executable lane.
                var header = new byte[32] { 0x37, 0x7a, 0xbc, 0xaf, 0x27, 0x1c, 0, 4,
                    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0 };
                Array.Copy(BitConverter.GetBytes(Crc(header.Skip(12))), 0, header, 8, 4);
                File.WriteAllBytes(archive, header);
                Notice(Stage(archive, root), "unsupported", "archive-unavailable");
            }
            else
            {
                using (var build = Process.Start(new ProcessStartInfo(tar, "--format=7zip -cf \"" + archive +
                    "\" -C \"" + folder + "\" \"source & data\"") { UseShellExecute = false, CreateNoWindow = true }))
                {
                    Need(build.WaitForExit(5000) && build.ExitCode == 0, "construct real 7z test fixture with Windows tar");
                }
                File.Delete(file);
                Directory.Delete(nested);
                var bytes = File.ReadAllBytes(archive);
                var result = Overview(Stage(archive, root), "7z", 1, 1, 3, 0);
                Need(result["compression"] == null && Rows(result).Any(x => (string)x["name"] == "source & data/ sample & notes.txt") &&
                    !Directory.Exists(nested), "Windows tar lists a real 7z without extracting it");
                bytes[32 + (int)BitConverter.ToUInt64(bytes, 12)] ^= 1;
                File.WriteAllBytes(archive, bytes);
                Notice(Stage(archive, root), "failed", "invalid-archive");
            }
            File.WriteAllBytes(archive, new byte[32]);
            Notice(Stage(archive, root), "failed", "invalid-archive");
        }
        finally
        {
            if (Directory.Exists(nested))
            {
                File.Delete(file);
                Directory.Delete(nested);
            }
        }
    }

    private static void Rar4File(BinaryWriter file, byte[] name, ushort flags, uint unpacked, int packed)
    {
        using (var body = new MemoryStream())
        using (var writer = new BinaryWriter(body))
        {
            writer.Write(packed); writer.Write(unpacked); writer.Write((byte)2); writer.Write(0u); writer.Write(0u);
            writer.Write((byte)29); writer.Write((byte)0x30); writer.Write((ushort)name.Length); writer.Write(0u); writer.Write(name);
            Rar4Block(file, 0x74, (ushort)(0x8000 | flags), body.ToArray());
            file.Write(Enumerable.Repeat((byte)0xA5, packed).ToArray());
        }
    }

    private static void Rar4Block(BinaryWriter file, byte type, ushort flags, byte[] fields)
    {
        var header = new[] { type }.Concat(BitConverter.GetBytes(flags))
            .Concat(BitConverter.GetBytes((ushort)(7 + fields.Length))).Concat(fields).ToArray();
        file.Write((ushort)Crc(header));
        file.Write(header);
    }

    private static void Rar5File(BinaryWriter file, string path, byte flags, byte unpacked, byte packed, bool encrypted)
    {
        byte[] name = Encoding.UTF8.GetBytes(path), extra = encrypted ? new byte[] { 36, 1, 0, 0, 15 }.Concat(new byte[32]).ToArray() : new byte[0];
        var header = new List<byte> { 2, (byte)((encrypted ? 1 : 0) | (packed == 0 ? 0 : 2)) };
        if (encrypted) header.Add((byte)extra.Length);
        if (packed != 0) header.Add(packed);
        header.AddRange(new byte[] { flags, unpacked, 0, 0, 0, (byte)name.Length });
        header.AddRange(name);
        header.AddRange(extra);
        Rar5Block(file, header.ToArray());
        file.Write(Enumerable.Repeat((byte)0xA5, packed).ToArray());
    }

    private static void Rar5Block(BinaryWriter file, byte[] fields)
    {
        var header = new[] { (byte)fields.Length }.Concat(fields).ToArray();
        file.Write(Crc(header)); file.Write(header);
    }

    private static uint Crc(IEnumerable<byte> data)
    {
        uint crc = UInt32.MaxValue;
        foreach (byte b in data)
        {
            crc ^= b;
            for (int i = 0; i < 8; ++i) crc = (crc >> 1) ^ ((crc & 1) == 0 ? 0 : 0xedb88320U);
        }
        return ~crc;
    }

    private static void Package(string path, params string[] parts)
    {
        using (var zip = new ZipArchive(File.Create(path), ZipArchiveMode.Create))
            for (int i = 0; i < parts.Length; i += 2)
                using (var text = new StreamWriter(zip.CreateEntry(parts[i]).Open(), new UTF8Encoding(false)))
                    text.Write(parts[i + 1]);
    }

    private static string Paragraph(string text) { return "<w:p><w:r><w:t>" + text + "</w:t></w:r></w:p>"; }

    private static string Relations(params string[] parts)
    {
        var result = new StringBuilder("<Relationships xmlns='" + Rel + "'>");
        for (int i = 0; i < parts.Length; i += 3)
            result.Append("<Relationship Id='" + parts[i] + "' Type='" + R + "/" + parts[i + 1] +
                "' Target='" + parts[i + 2] + "'/>");
        return result.Append("</Relationships>").ToString();
    }

    private static string Slide(string title, string point)
    {
        return "<p:sld xmlns:p='" + P + "' xmlns:a='" + A + "'><p:cSld><p:spTree>" +
            "<p:sp><p:nvSpPr><p:nvPr><p:ph type='title'/></p:nvPr></p:nvSpPr>" +
            "<p:txBody><a:p><a:r><a:t>" + title + "</a:t></a:r></a:p></p:txBody></p:sp>" +
            "<p:sp><p:txBody><a:p><a:r><a:t>" + point + "</a:t></a:r></a:p></p:txBody></p:sp>" +
            "</p:spTree></p:cSld></p:sld>";
    }

    private static Dictionary<string, object> Stage(string path, string root, bool strict = true, string language = "en")
    {
        using (var request = PreviewRequest.Stage(path, root, strictAccess: strict, language: language))
        {
            Need(request != null, "request staged");
            var data = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(File.ReadAllText(request.RequestPath));
            Need(Directory.GetFiles(Path.GetDirectoryName(request.RequestPath)).Single() == request.RequestPath &&
                !data.ContainsKey("editable") && !data.ContainsKey("saveMode"),
                "request stages only its descriptor and never has a save capability");
            return data;
        }
    }

    private static string OfficeBody(Dictionary<string, object> data, bool truncated)
    {
        Need(data.ContainsKey("body") && (string)data["bodyFormat"] == "office-markdown" &&
            (bool)data["truncated"] == truncated && !(bool)data["openable"], "Office body, truncation and Locate action");
        return (string)data["body"];
    }

    private static void Notice(Dictionary<string, object> data, string kind, string code)
    {
        Need(data.ContainsKey("notice") && !(bool)data["openable"] && !data.ContainsKey("body") &&
            !data.ContainsKey("overview"), "notice preserves Locate without partial payload: " + code);
        var notice = (Dictionary<string, object>)data["notice"];
        Need((string)notice["kind"] == kind && (string)notice["code"] == code,
            "expected " + kind + "/" + code + ", got " + notice["kind"] + "/" + notice["code"]);
    }

    private static Dictionary<string, object> Overview(Dictionary<string, object> data, string kind,
        int files, int folders, int bytes, int packed)
    {
        Need(data.ContainsKey("overview"), "overview available for " + kind + ": " + new JavaScriptSerializer().Serialize(data));
        var result = (Dictionary<string, object>)data["overview"];
        Need((string)result["kind"] == kind && (int)result["files"] == files && (int)result["folders"] == folders &&
            (int)result["total"] == files + folders && (int)result["bytes"] == bytes && (int)result["packedBytes"] == packed,
            "consistent catalog totals and sizes");
        return result;
    }

    private static Dictionary<string, object>[] Rows(Dictionary<string, object> data)
    {
        return ((System.Collections.IEnumerable)data["entries"]).Cast<Dictionary<string, object>>().ToArray();
    }

    private static void Need(bool value, string title)
    {
        if (!value) throw new Exception("Catalog test failed: " + title);
    }
}
