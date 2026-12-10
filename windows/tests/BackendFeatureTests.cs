using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Runtime.InteropServices;
using System.Text;
using System.Web.Script.Serialization;

internal static partial class RequestTests
{
    private static Dictionary<string, object> ObjectAt(Dictionary<string, object> obj, string name)
    { return (Dictionary<string, object>)obj[name]; }

    private static Dictionary<string, object> At(ArrayList items, int index)
    { return (Dictionary<string, object>)items[index]; }

    // Fixture writer only. Use UTF-16 for paths and explicitly NUL-terminated UTF-8 for SQL.
    private sealed class SqliteFixture : IDisposable
    {
        [DllImport("winsqlite3.dll", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        private static extern int sqlite3_open16([MarshalAs(UnmanagedType.LPWStr)] string path, out IntPtr db);

        [DllImport("winsqlite3.dll", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        private static extern int sqlite3_exec(IntPtr db, byte[] sql, IntPtr callback, IntPtr context, IntPtr error);

        [DllImport("winsqlite3.dll", CallingConvention = CallingConvention.Cdecl, ExactSpelling = true)]
        private static extern int sqlite3_close(IntPtr db);

        private IntPtr db;

        internal SqliteFixture(string path)
        {
            int status = sqlite3_open16(path, out db);
            if (status == 0) return;
            Dispose();
            throw new InvalidOperationException("Cannot open SQLite fixture: " + status + " (" + path + ")");
        }

        internal void Exec(string sql)
        {
            int status = sqlite3_exec(db, Encoding.UTF8.GetBytes(sql + "\0"), IntPtr.Zero, IntPtr.Zero, IntPtr.Zero);
            Require(status == 0, "SQLite fixture SQL failed (" + status + "): " + sql);
        }

        public void Dispose()
        {
            if (db == IntPtr.Zero) return;
            int status = sqlite3_close(db);
            db = IntPtr.Zero;
            Require(status == 0, "SQLite fixture closes: " + status);
        }
    }

    private static PreviewRequest StageSqlite(string path, string root, bool cli)
    {
        var request = PreviewRequest.Stage(path, root, strictAccess: cli, cliActions: cli, sessionParts: true);
        Require(request != null, "SQLite request publishes (" + (cli ? "CLI" : "Explorer") + ")");
        return request;
    }

    private static Dictionary<string, object> ReadSqliteTablePart(PreviewRequest request,
        Dictionary<string, object> offer, int revision, int index, string status = "ok")
    {
        const string operation = "sqlite-table", result = "part-sqlite-table-result.json";
        if (request.Has(result)) File.Delete(Path.Combine(Path.GetDirectoryName(request.RequestPath), result));
        WriteSessionFile(request, "part-sqlite-table.json", new JavaScriptSerializer().Serialize(new {
            session = offer["session"], generation = offer["generation"], operation, revision, index
        }));
        request.CheckContentActions(() => true);
        Require(System.Threading.SpinWait.SpinUntil(() => request.Has(result), 4000),
            "SQLite mailbox publishes a response for index " + index);
        var reply = ReadSessionFile(request, result);
        Require(Object.Equals(reply["status"], status) && Object.Equals(reply["operation"], operation) &&
            Object.Equals(reply["session"], offer["session"]) && Object.Equals(reply["generation"], offer["generation"]) &&
            Object.Equals(reply["revision"], revision) && Object.Equals(reply["index"], index),
            "SQLite mailbox acknowledges table index " + index + " with " + status + " (got " + reply["status"] + ")");
        return ObjectAt(reply, "value");
    }

    private static void CheckNotebook(string fixture, string root)
    {
        string source = Path.Combine(fixture, "实验.IPYNB");
        foreach (bool cli in new[] { false, true })
        {
            foreach (string contents in new[] {
                "{\"nbformat\":4,\"cells\":[{\"cell_type\":\"markdown\",\"source\":\"# Test\"}," +
                "{\"cell_type\":\"code\",\"source\":\"42\",\"outputs\":[{\"output_type\":\"display_data\"," +
                "\"data\":{\"text/html\":\"<script>unused()</script>\",\"image/png\":\"ignored\"}}]}]}",
                "{broken", "{\"not\":\"a notebook\"}" })
            {
                File.WriteAllText(source, contents, Encoding.UTF8);
                var bytes = File.ReadAllBytes(source);
                string dir;
                using (var request = PreviewRequest.Stage(source, root, strictAccess:cli, cliActions:cli))
                {
                    dir = Path.GetDirectoryName(request.RequestPath);
                    var data = ReadSessionFile(request, "request.previewreq");
                    Require(Object.Equals(data["notebook"], true) && !data.ContainsKey("body") &&
                        !data.ContainsKey("editable") && !data.ContainsKey("saveMode"), "Notebook uses read-only staging");
                    Require(File.ReadAllBytes(Path.Combine(dir, "notebook.json")).SequenceEqual(bytes),
                        "Notebook bytes reach the common parser unchanged, including invalid input");
                    WriteSessionFile(request,"save.json","{\"revision\":1,\"body\":\"changed\"}");
                    request.CheckSave();
                }
                Require(!File.Exists(Path.Combine(dir, "notebook.json")) && File.ReadAllBytes(source).SequenceEqual(bytes),
                    "Notebook staging is cleaned up and cannot write back");
            }
            using (var file = File.Create(source)) file.SetLength(4 * 1024 * 1024 + 1);
            using (var request = PreviewRequest.Stage(source, root, strictAccess:cli, cliActions:cli))
            {
                RequireNotice(ReadSessionFile(request,"request.previewreq"),"limit","notebook-limit");
                Require(!request.Has("notebook.json"), "Oversized notebook is never copied");
            }
        }
    }

    private static void CheckSqlite(string fixture, string root)
    {
        string sources = Directory.CreateDirectory(Path.Combine(fixture, "sqlite-fixtures")).FullName;
        string path = Path.Combine(sources, "预览.db");
        const string firstName = "a\"表", bulkName = "m \"select";
        string emptyName = "z_empty_" + new string('z', 160);
        string longText = new string('长', 240), longName = "label_" + new string('n', 160);
        string longType = "TYPE_" + new string('T', 160);
        using (var db = new SqliteFixture(path))
        {
            db.Exec("PRAGMA journal_mode=DELETE; BEGIN;");
            db.Exec("CREATE TABLE " + emptyName + " (unused TEXT);");
            db.Exec("CREATE TABLE \"m \"\"select\" (seq INTEGER PRIMARY KEY, " + longName + " " + longType + ", " +
                String.Join(", ", Enumerable.Range(1, 16).Select(i => "extra" + i + " TEXT")) + ");");
            db.Exec("WITH RECURSIVE n(i) AS (VALUES(1) UNION ALL SELECT i+1 FROM n WHERE i<201) " +
                "INSERT INTO \"m \"\"select\" (seq, " + longName + ") SELECT i, 'bulk' FROM n;");
            db.Exec("CREATE TABLE \"a\"\"表\" (id INTEGER PRIMARY KEY AUTOINCREMENT, \"数\"\"值\" REAL, " +
                "derived TEXT GENERATED ALWAYS AS (memo || '!') VIRTUAL, memo TEXT, bytes BLOB, missing TEXT, " +
                "stored INTEGER GENERATED ALWAYS AS (id % 10) STORED);");
            db.Exec("INSERT INTO \"a\"\"表\" (id, \"数\"\"值\", memo, bytes) VALUES " +
                "(9223372036854775807, 1.25, '" + longText + "', zeroblob(257));");
            db.Exec("CREATE VIEW a_view AS SELECT * FROM \"a\"\"表\"; CREATE VIRTUAL TABLE a_search USING fts4(body); COMMIT;");
        }

        var original = File.ReadAllBytes(path);
        var stamp = File.GetLastWriteTimeUtc(path);
        var attributes = File.GetAttributes(path);
        foreach (bool cli in new[] { false, true })
        {
            // Explorer reads a writable database without modifying it; CLI must also work
            // when the source has Windows' read-only attribute, without a CLI read-only override.
            var expectedAttributes = cli ? attributes | FileAttributes.ReadOnly : attributes;
            File.SetAttributes(path, expectedAttributes);
            try
            {
                using (var request = StageSqlite(path, root, cli))
                {
                    var data = ReadSessionFile(request, "request.previewreq");
                    Require(data.ContainsKey("sqlite") && !data.ContainsKey("notice") && !data.ContainsKey("body") &&
                        !data.ContainsKey("editable") && !data.ContainsKey("saveMode"), "SQLite stages a read-only preview");
                    var sqlite = ObjectAt(data, "sqlite");
                    var tables = (ArrayList)sqlite["tables"];
                    Require(tables.Count == 3 && Object.Equals(tables[0], firstName) && Object.Equals(tables[1], bulkName) &&
                        tables[2] is string && ((string)tables[2]).Length <= 120 &&
                        ((string)tables[2]).StartsWith("z_empty_", StringComparison.Ordinal) &&
                        Object.Equals(sqlite["tablesLimited"], false),
                        "SQLite sorts user tables and excludes internal, view, virtual and shadow entries");
                    var first = ObjectAt(sqlite, "first");
                    var columns = (ArrayList)first["columns"];
                    Require(columns.Cast<Dictionary<string, object>>().Select(c => c["name"]).SequenceEqual(
                        new[] { "id", "数\"值", "memo", "bytes", "missing" }) &&
                        columns.Cast<Dictionary<string, object>>().Select(c => c["type"]).SequenceEqual(
                        new[] { "INTEGER", "REAL", "TEXT", "BLOB", "TEXT" }),
                        "SQLite first table is alphabetical; quoted columns survive and generated columns are excluded");
                    var row = (ArrayList)((ArrayList)first["rows"]).Cast<object>().Single();
                    Require(row.Count == 5 && Object.Equals(row[0], "9223372036854775807") &&
                        Object.Equals(row[1], "1.25") && row[2] is string && ((string)row[2]).Length <= 96 &&
                        ((string)row[2]).StartsWith("长长", StringComparison.Ordinal) &&
                        ((string)row[2]).EndsWith("…", StringComparison.Ordinal) &&
                        Object.Equals(row[3], 257) && row[4] == null &&
                        Object.Equals(first["rowsLimited"], false) && Object.Equals(first["columnsLimited"], true),
                        "SQLite preserves numeric strings, bounds Unicode text, and represents blobs by byte count and NULL by null");

                    var offer = ObjectAt(data, "sessionParts");
                    Require(Object.Equals(offer["version"], 1) && Object.Equals(offer["generation"], 1) &&
                        Object.Equals(offer["session"], Path.GetFileName(Path.GetDirectoryName(request.RequestPath))) &&
                        Object.Equals(offer["kind"], "sqlite"),
                        "SQLite offers the v1 mailbox for its own session");
                    WriteSessionFile(request, "ready", "");
                    var bulk = ReadSqliteTablePart(request, offer, 1, 1);
                    columns = (ArrayList)bulk["columns"];
                    var rows = (ArrayList)bulk["rows"];
                    Require(columns.Count == 16 && rows.Count == 200 && Object.Equals(bulk["columnsLimited"], true) &&
                        Object.Equals(bulk["rowsLimited"], true) && rows.Cast<ArrayList>().All(r => r.Count == 16),
                        "SQLite clips a wide, long table to 16 columns and 200 rows");
                    string name = (string)At(columns, 1)["name"], type = (string)At(columns, 1)["type"];
                    Require(Object.Equals(At(columns, 0)["name"], "seq") && name.Length <= 120 && type.Length <= 120 &&
                        name.StartsWith("label_", StringComparison.Ordinal) && type.StartsWith("TYPE_", StringComparison.Ordinal) &&
                        rows.Cast<ArrayList>().All(r => r[0] is string && Object.Equals(r[1], "bulk")),
                        "SQLite switches to the quoted table's own bounded schema and data");

                    var empty = ReadSqliteTablePart(request, offer, 2, 2);
                    Require(Object.Equals(At((ArrayList)empty["columns"], 0)["name"], "unused") && ((ArrayList)empty["rows"]).Count == 0 &&
                        Object.Equals(empty["rowsLimited"], false) && Object.Equals(empty["columnsLimited"], false),
                        "SQLite empty table still exposes its schema");
                    var again = ReadSqliteTablePart(request, offer, 3, 0);
                    var firstRow = (ArrayList)((ArrayList)again["rows"])[0];
                    Require(Object.Equals(At((ArrayList)again["columns"], 0)["name"], "id") &&
                        firstRow.Cast<object>().SequenceEqual(row.Cast<object>()),
                        "SQLite index zero returns to the staged first table");
                    Require(Directory.GetFileSystemEntries(sources).SequenceEqual(new[] { path }),
                        "SQLite creates no journal, WAL, SHM or other sidecar during preview");
                }
                Require(Directory.GetFileSystemEntries(sources).SequenceEqual(new[] { path }) &&
                    File.GetLastWriteTimeUtc(path) == stamp && File.GetAttributes(path) == expectedAttributes &&
                    File.ReadAllBytes(path).SequenceEqual(original), "SQLite leaves source bytes, timestamp and attributes intact");
            }
            finally { File.SetAttributes(path, attributes); }
        }

        foreach (string extension in new[] { ".sqlite", ".sqlite3" })
        {
            string copy = Path.Combine(sources, "copy" + extension);
            File.Copy(path, copy);
            using (var request = StageSqlite(copy, root, false))
                Require(ReadSessionFile(request, "request.previewreq").ContainsKey("sqlite"),
                    "SQLite recognizes " + extension + " with the correct signature");
        }

        string many = Path.Combine(sources, "many.db");
        string[] names = Enumerable.Range(100, 129).Select(i => "t" + i).ToArray();
        using (var db = new SqliteFixture(many))
            db.Exec("BEGIN;" + String.Concat(names.Reverse().Select(name => "CREATE TABLE " + name + " (n INTEGER);")) + "COMMIT;");
        using (var request = StageSqlite(many, root, false))
        {
            var sqlite = ObjectAt(ReadSessionFile(request, "request.previewreq"), "sqlite");
            Require(Object.Equals(sqlite["tablesLimited"], true) &&
                ((ArrayList)sqlite["tables"]).Cast<string>().SequenceEqual(names.Take(128)),
                "SQLite returns at most the first 128 alphabetically sorted user tables");
        }

        using (var request = StageSqlite(path, root, false))
        {
            var offer = ObjectAt(ReadSessionFile(request, "request.previewreq"), "sessionParts");
            WriteSessionFile(request, "ready", "");
            File.SetLastWriteTimeUtc(path, stamp.AddMinutes(-5));
            Require(ReadSqliteTablePart(request, offer, 1, 1, "failed") == null,
                "SQLite will not read a part from a changed source snapshot");
        }

        string other = Path.Combine(sources, "not-sqlite.db"), corrupt = Path.Combine(sources, "corrupt.db");
        File.WriteAllBytes(other, new byte[] { 0, 1, 0xff, 0, 0xfa, 0x15, 0x83, 0x22, 0, 0, 0x36, 0x19, 0, 0, 0, 0 });
        byte[] header = new byte[4096];
        Encoding.ASCII.GetBytes("SQLite format 3\0").CopyTo(header, 0);
        header[17] = 3; // Invalid page size despite a recognizable SQLite signature.
        File.WriteAllBytes(corrupt, header);
        using (var locker = new SqliteFixture(path))
        {
            // A SQLite lock leaves the raw header readable, unlike FileShare.None.
            locker.Exec("BEGIN EXCLUSIVE;");
            foreach (bool cli in new[] { false, true })
            {
                using (var request = StageSqlite(other, root, cli))
                    RequireNotice(ReadSessionFile(request, "request.previewreq"), "unsupported", "unsupported-type");
                foreach (string unavailable in new[] { corrupt, path })
                    using (var request = StageSqlite(unavailable, root, cli))
                        RequireNotice(ReadSessionFile(request, "request.previewreq"), "failed", "sqlite-unavailable");
            }
            locker.Exec("ROLLBACK;");
        }
    }

    private static Dictionary<string, object> Chunk(PreviewRequest request, int revision, string action, long? offset = null)
    {
        WriteSessionFile(request, "text-chunk.json", "{\"revision\":" + revision + ",\"action\":\"" + action + "\"" +
            (offset.HasValue ? ",\"offset\":" + offset : "") + "}");
        request.CheckTextChunk(() => true);
        return ReadSessionFile(request, "text-chunk-result.json");
    }

    private static void CheckTextChunks(string fixture, string root)
    {
        CheckLateTextEncoding(fixture, root);
        CheckContiguousTextPages(fixture, root);
        CheckTextPageSharing(fixture, root);
        string path = Path.Combine(fixture, "page.log");
        int limit = PreviewEdit.TextLimit;
        foreach (var codec in new Encoding[] { new UTF8Encoding(false), new UnicodeEncoding(false, true),
            new UnicodeEncoding(true, true), Encoding.GetEncoding(54936) })
        {
            string marker = codec.CodePage == 54936 ? "中文" : "";
            string prefix = marker + new string('x',
                (limit - codec.GetPreamble().Length - codec.GetByteCount(marker)) / codec.GetByteCount("x") - 1);
            var boundedLines = new StringBuilder(prefix);
            for (int i = 1024; i < boundedLines.Length; i += 1024) boundedLines[i] = '\n';
            string text = boundedLines.ToString() + "😀终" + new string('中', limit / 2) + "\r\nlast 行😀";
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
        // The unchanged ASCII head must retain exactly the same bytes and
        // offsets, and the fast path must not hide a control late in the head.
        var ascii = String.Concat(Enumerable.Repeat("record\t" + new string('x',64) + "\n",limit / 32));
        File.WriteAllText(path, ascii, new UTF8Encoding(false));
        using (var r = PreviewRequest.Stage(path,root))
        {
            var d = ReadSessionFile(r,"request.previewreq");
            Require((string)d["body"] == ascii.Substring(0,limit) &&
                (int)ObjectAt(d,"textPaging")["chunkEnd"] == limit, "unchanged ASCII page and exact next offset");
        }
        var clipped = "first\tline\r\n" + new string('x', PreviewEdit.ColumnLimit);
        var overlong = clipped + "next\r\n" + ascii;
        File.WriteAllText(path, overlong, new UTF8Encoding(false));
        using (var r = PreviewRequest.Stage(path, root))
        {
            var d = ReadSessionFile(r, "request.previewreq");
            Require((string)d["body"] == clipped && (int)ObjectAt(d, "textPaging")["chunkEnd"] == clipped.Length,
                "ASCII head preserves CRLF and stops at the first overlong column");
            WriteSessionFile(r, "ready", "");
            Require(((string)Chunk(r, 1, "next")["body"]).StartsWith("next\r\n", StringComparison.Ordinal),
                "next begins exactly where the bounded ASCII head stopped");
        }
        File.WriteAllText(path, overlong.Insert(clipped.Length + 50, "\u007f"), new UTF8Encoding(false));
        using (var r = PreviewRequest.Stage(path, root))
            Require(ReadSessionFile(r, "request.previewreq").ContainsKey("notice"),
                "a control behind the clipped ASCII head still invalidates the sample");
        File.WriteAllText(path, ascii.Insert(limit - 1,"\u007f"),new UTF8Encoding(false));
        using (var r = PreviewRequest.Stage(path,root))
        {
            Require(ReadSessionFile(r,"request.previewreq").ContainsKey("notice"), "late control in a paged head is still rejected");
            WriteSessionFile(r, "ready", "");
            WriteSessionFile(r, "text-chunk.json", "{\"revision\":1,\"action\":\"tail\"}");
            r.CheckTextChunk(() => true);
            Require(!r.Has("text-chunk-result.json"), "rejected head cannot serve a later page");
        }
    }

    private static void CheckContiguousTextPages(string fixture, string root)
    {
        string record = "{\"message\":\"" + new string('x', PreviewEdit.ColumnLimit - 13) +
            "😀中文" + new string('y', PreviewEdit.ColumnLimit) + "\"}\r\n";
        foreach (bool dense in new[] { false, true })
        foreach (var codec in new Encoding[] { new UTF8Encoding(true), new UnicodeEncoding(true, true), Encoding.GetEncoding(54936) })
        {
            string path = Path.Combine(fixture, dense ? "dense.log" : "records.jsonl");
            string source = String.Concat(Enumerable.Repeat(dense ? "中😀\r\n" : record, dense ? 50000 : 28));
            File.WriteAllText(path, source, codec);
            var bytes = File.ReadAllBytes(path);
            using (var request = PreviewRequest.Stage(path, root))
            {
                var page = ReadSessionFile(request, "request.previewreq");
                string first = (string)page["body"];
                int cursor = 0, revision = 0, bom = codec.GetPreamble().Length;
                WriteSessionFile(request, "ready", "");
                while (true)
                {
                    var range = ObjectAt(page, "textPaging");
                    int end = (int)range["chunkEnd"];
                    Require((int)range["chunkStart"] == cursor && end > cursor && end - cursor <= PreviewEdit.TextLimit &&
                        (string)page["body"] == codec.GetString(bytes, cursor + bom, end - cursor - bom),
                        "every displayed page exactly decodes its consecutive source bytes (" + path + ", " + codec.WebName + ")");
                    cursor = end;
                    bom = 0;
                    if (!(bool)range["hasNext"]) break;
                    page = Chunk(request, ++revision, "next", cursor);
                    Require((string)page["status"] == "ok", "can continue a long JSONL record or dense log");
                }
                Require(cursor == bytes.Length, "no bytes dropped before EOF");
                page = Chunk(request, ++revision, "head");
                Require((string)page["body"] == first &&
                    (int)ObjectAt(page, "textPaging")["chunkEnd"] == codec.GetPreamble().Length + codec.GetByteCount(first),
                    "restored head uses the original bounded endpoint");
            }
        }
    }

    private static void CheckTextPageSharing(string fixture, string root)
    {
        string target = Directory.CreateDirectory(Path.Combine(fixture, "paging-source")).FullName;
        string alias = Path.Combine(fixture, "paging-link"), file = Path.Combine(target, "busy.log");
        CreateJunction(alias, target);
        try
        {
            foreach (bool linked in new[] { false, true })
            {
                string path = linked ? Path.Combine(alias, "busy.log") : file;
                File.WriteAllText(file, new string('a', PreviewEdit.TextLimit * 2), new UTF8Encoding(false));
                using (var writer = linked ? null : File.Open(file, FileMode.Open, FileAccess.Write, FileShare.ReadWrite))
                using (var request = PreviewRequest.Stage(path, root))
                {
                    var head = ObjectAt(ReadSessionFile(request, "request.previewreq"), "textPaging");
                    WriteSessionFile(request, "ready", "");
                    using (var lockAfterOpen = linked ? File.Open(file, FileMode.Open, FileAccess.Write, FileShare.None) : null)
                    {
                        var blocked = Chunk(request, 1, "next");
                        Require((string)blocked["status"] == "busy" && !blocked.ContainsKey("body") && !blocked.ContainsKey("textPaging"),
                            "writer blocks paging without publishing bytes or invalidating the session");
                    }
                    if (writer != null) writer.Dispose();
                    var retry = Chunk(request, 2, "next");
                    Require((string)retry["status"] == "ok" &&
                        Object.Equals(ObjectAt(retry, "textPaging")["chunkStart"], head["chunkEnd"]),
                        "retry after releasing an unchanged writer resumes at the same byte");
                    string other = file + ".replacement";
                    File.Copy(file, other);
                    File.SetLastWriteTimeUtc(other, File.GetLastWriteTimeUtc(file));
                    File.Replace(other, file, null);
                    var changed = Chunk(request, 3, "head");
                    Require((string)changed["status"] == "changed" && !changed.ContainsKey("body"),
                        "replacement with identical bytes and timestamp cannot satisfy snapshot identity");
                }
            }
        }
        finally { Directory.Delete(alias); }
    }

    private static void CheckLateTextEncoding(string fixture, string root)
    {
        var utf8 = new UTF8Encoding(false);
        var gbk = Encoding.GetEncoding(936);
        string path = Path.Combine(fixture, "late.ts");
        string comments = String.Concat(Enumerable.Repeat("// Copyright and generated source header\r\n", 1200));
        string code = "const message = \"中文\";\r\n";
        foreach (var codec in new Encoding[] { utf8, gbk, new UnicodeEncoding(false, false), new UnicodeEncoding(true, false) })
        {
            File.WriteAllText(path, comments + code, codec);
            using (var request = PreviewRequest.Stage(path, root))
            {
                var data = ReadSessionFile(request, "request.previewreq");
                string encoding = (string)data["encoding"];
                Require((string)data["body"] == (comments + code).Replace("\r\n", "\n") &&
                    !(bool)data["truncated"] &&
                    (codec == gbk ? encoding == "gbk" || encoding == "gb18030" :
                        encoding == (codec == utf8 ? "utf-8" : codec.CodePage == 1200 ? "utf-16le" : "utf-16be")),
                    "encoding detection includes Chinese code after 48+ KiB of ASCII comments (" + codec.WebName + ")");
                Require(codec == utf8 ? (string)data["saveMode"] == "manual" :
                    (string)ObjectAt(data, "readOnly")["readOnlyReason"] == "non-utf8",
                    "late encoding evidence preserves write-back protection");
            }
        }

        foreach (bool bigEndian in new[] { false, true })
        {
            var codec = new UnicodeEncoding(bigEndian, false);
            string header = String.Concat(Enumerable.Repeat("\t\r\n", 700));
            File.WriteAllText(path, header + "// Generated source\r\n" + code, codec);
            using (var request = PreviewRequest.Stage(path, root))
            {
                var data = ReadSessionFile(request, "request.previewreq");
                object encoding;
                Require(data.TryGetValue("encoding", out encoding) && Object.Equals(encoding, bigEndian ? "utf-16be" : "utf-16le"),
                    "a BOM-less UTF-16 whitespace header identifies the ASCII byte lane");
            }
        }

        path = Path.Combine(fixture, "late.log");
        int limit = PreviewEdit.TextLimit;
        string ascii = String.Concat(Enumerable.Repeat(new string('x', 79) + "\n", limit / 80));
        foreach (var codec in new Encoding[] { utf8, gbk, Encoding.GetEncoding(54936) })
        {
            string marker = codec == utf8 ? "😀" : codec == gbk ? "中" : "𠀀";
            int width = codec.GetByteCount(marker);
            for (int split = 0; split < width; split++)
            {
                string head = ascii.Substring(0, limit - split);
                string rest = marker + "\nEND\n";
                string context = " (" + codec.WebName + ", " + split + " bytes in head)";
                File.WriteAllText(path, head + rest, codec);
                using (var request = PreviewRequest.Stage(path, root))
                {
                    var data = ReadSessionFile(request, "request.previewreq");
                    object body;
                    Require(data.TryGetValue("body", out body) && (string)body == head &&
                        (int)ObjectAt(data, "textPaging")["chunkEnd"] == head.Length,
                        "first non-ASCII code point does not leak into the preview budget" + context);
                    WriteSessionFile(request, "ready", "");
                    var next = Chunk(request, 1, "next");
                    Require((string)next["status"] == "ok" && (string)next["body"] == rest &&
                        (int)ObjectAt(next, "textPaging")["chunkStart"] == head.Length &&
                        (int)ObjectAt(next, "textPaging")["chunkEnd"] == head.Length + codec.GetByteCount(rest),
                        "the first non-ASCII code point survives on the next page" + context);
                    var offset = Chunk(request, 2, "next", head.Length + 1);
                    Require((string)offset["status"] == "ok" && (string)offset["body"] == "\nEND\n" &&
                        (int)ObjectAt(offset, "textPaging")["chunkStart"] == head.Length + width,
                        "seek inside the first non-ASCII code point rounds forward" + context);
                    Require((string)Chunk(request, 3, "head")["body"] == head,
                        "returning to the head preserves its byte projection" + context);
                }
            }
        }

        string line = new string('x', PreviewEdit.ColumnLimit - 1);
        File.WriteAllText(path, line + "😀" + new string('z', limit) + "\r\n下一行", utf8);
        using (var request = PreviewRequest.Stage(path, root))
        {
            var data = ReadSessionFile(request, "request.previewreq");
            Require((bool)data["truncated"] && (string)data["body"] == line &&
                (int)ObjectAt(data, "textPaging")["chunkEnd"] == line.Length,
                "long single-line head ends immediately before the surrogate pair");
            WriteSessionFile(request, "ready", "");
            var next = Chunk(request, 1, "next");
            Require((string)next["status"] == "ok" && ((string)next["body"]).StartsWith("😀", StringComparison.Ordinal) &&
                (int)ObjectAt(next, "textPaging")["chunkStart"] == line.Length, "next resumes at the unshown surrogate pair");
        }
        string lines = String.Concat(Enumerable.Repeat("record\n", PreviewEdit.LineLimit - 1)) + "last";
        File.WriteAllText(path, lines + "\n" + new string('z', limit), utf8);
        using (var request = PreviewRequest.Stage(path, root))
        {
            var data = ReadSessionFile(request, "request.previewreq");
            Require((bool)data["truncated"] && (string)data["body"] == lines &&
                (int)ObjectAt(data, "textPaging")["chunkEnd"] == lines.Length, "4,000-line head stops before the unshown newline");
        }
    }

    private static byte[] TinyJpeg(int width = 64, int height = 40)
    {
        using (var bitmap = new Bitmap(width, height))
        using (var memory = new MemoryStream())
        {
            using (var dc = Graphics.FromImage(bitmap)) dc.Clear(Color.Orange);
            bitmap.Save(memory, ImageFormat.Jpeg);
            return memory.ToArray();
        }
    }

    private static bool AllowMissingHostedWebpCodec()
    {
        return Environment.GetEnvironmentVariable("FLASHPEEK_CI_ALLOW_MISSING_WEBP") == "1";
    }

    private static string DiagnoseWebpCodec(string fixture, string source, string worker, string mode, out bool classMissing)
    {
        // Microsoft distributes the WebP WIC decoder as an extension; a Server
        // runner can lack the registered COM class. Independently activate the
        // documented decoder CLSID before attributing a worker error to this.
        // https://learn.microsoft.com/windows/win32/wic/native-wic-codecs
        const int notRegistered = unchecked((int)0x80040154);
        int activation = 0;
        try
        {
            var clsid = new Guid("7693e886-51c9-4070-8419-9f70738ec8fa");
            object decoder = Activator.CreateInstance(Type.GetTypeFromCLSID(clsid, true));
            Marshal.ReleaseComObject(decoder);
        }
        catch (COMException error) { activation = error.ErrorCode; }

        classMissing = false;
        string output = Path.Combine(fixture, "webp-diagnostic.png");
        try
        {
            using (var process = Process.Start(new ProcessStartInfo(worker, mode + " \"" + source + "\" \"" + output + "\"") {
                UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true,
                WorkingDirectory = Path.GetDirectoryName(worker)
            }))
            {
                var stdout = process.StandardOutput.ReadToEndAsync();
                var stderr = process.StandardError.ReadToEndAsync();
                if (!process.WaitForExit(5000))
                {
                    process.Kill();
                    process.WaitForExit();
                    return "WIC activation 0x" + activation.ToString("X8") + "; worker timed out";
                }
                string diagnostic = stderr.GetAwaiter().GetResult().Trim();
                classMissing = activation == notRegistered && process.ExitCode == 1 &&
                    diagnostic.Equals("FlashPeekMedia error 80040154", StringComparison.OrdinalIgnoreCase);
                return "WIC activation 0x" + activation.ToString("X8") + "; worker exit " + process.ExitCode +
                    "; stdout " + stdout.GetAwaiter().GetResult().Trim() + "; stderr " + diagnostic;
            }
        }
        finally { File.Delete(output); }
    }

    private static void CheckMediaLoading(string fixture, string root, string worker)
    {
        byte[] outside = TinyJpeg(1400, 850);
        foreach (int width in new[] { 1024, 64, 0 })
        {
            var embedded = width == 0 ? new byte[40] : TinyJpeg(width, 512);
            string raf = Path.Combine(fixture, "priority-" + width + ".raf");
            var header = new byte[96];
            Encoding.ASCII.GetBytes("FUJIFILMCCD-RAW ").CopyTo(header, 0);
            BitConverter.GetBytes(96 + outside.Length).Reverse().ToArray().CopyTo(header, 84);
            BitConverter.GetBytes(embedded.Length).Reverse().ToArray().CopyTo(header, 88);
            using (var stream = File.Create(raf))
            {
                stream.Write(header, 0, header.Length); stream.Write(outside, 0, outside.Length);
                stream.Write(embedded, 0, embedded.Length);
            }
            using (var request = PreviewRequest.Stage(raf, root, worker))
                Require((int)ReadSessionFile(request, "request.previewreq")["width"] == (width == 1024 ? 1024 : 1400),
                    "RAF trusts a decodable window-sized explicit JPEG, otherwise recovers the larger fallback");
        }

        // Two frames, first includes both transparent and half-alpha pixels.
        const string animation = "UklGRogAAABXRUJQVlA4WAoAAAASAAAABAAAAgAAQU5JTQYAAAAAAAAAAABBTk1GLAAAAAAAAAAAAAQAAAIAAGQAAAJWUDhMFAAAAC8EgAAQDzCAQzEIAxjwuMdHRP/DQU5NRigAAAAAAAAAAAAEAAACAABkAAAAVlA4TA8AAAAvBIAAAAcQ0f/+ByKi/wEA";
        string source = Path.Combine(fixture, "moving.webp");
        File.WriteAllBytes(source, Convert.FromBase64String(animation));
        using (var cache = new PreviewImages())
        for (int pass = 0; pass < 3; ++pass)
        using (var request = PreviewRequest.Stage(source, root, pass == 0 ? worker : null, cache: cache))
        {
            var data = ReadSessionFile(request, "request.previewreq");
            object view;
            if (!data.TryGetValue("visualSource", out view) || !(view is Dictionary<string, object>))
            {
                bool classMissing;
                string diagnostic = DiagnoseWebpCodec(fixture, source, worker, "webp-first", out classMissing);
                if (pass == 0 && classMissing && AllowMissingHostedWebpCodec())
                {
                    RequireNotice(data, "failed", "invalid-image");
                    Console.WriteLine("Animated WebP decode, alpha, and cache checks not exercised: both WIC and the worker report the decoder class is unregistered. " + diagnostic);
                    break; // Always continue to the GIF and other independent checks.
                }
                Require(false, "animated WebP pass " + pass + "; staged " + new JavaScriptSerializer().Serialize(data) + "; " + diagnostic);
            }
            var visual = (Dictionary<string, object>)view;
            string staged = Path.Combine(Path.GetDirectoryName(request.RequestPath), (string)visual["asset"]);
            Require(Object.Equals(visual["deferred"], true) && data.ContainsKey("image"), "verified first frame even on cache hit without worker");
            using (var image = new Bitmap(Path.Combine(root, (string)data["image"])))
                Require(image.Size == new Size(5, 3) && image.GetPixel(0, 0).A == 0 && image.GetPixel(4, 2).A == 128,
                    "animated WebP static frame preserves canvas and alpha");
            request.CheckAnimation(() => true);
            Require(!File.Exists(staged), "no whole animation read or copy before first frame ready");
            WriteSessionFile(request, "ready", "");
            if (pass == 2) File.AppendAllText(source, "different");
            request.CheckAnimation(() => true);
            if (pass == 2) Require(!File.Exists(staged), "deferred copy refuses a changed source");
            else Require(File.ReadAllBytes(staged).SequenceEqual(File.ReadAllBytes(source)), "atomic staged animation matches snapshot");
        }
        string gif = Path.Combine(fixture, "single.gif");
        using (var frame = new Bitmap(16, 8)) frame.Save(gif, ImageFormat.Gif);
        using (var cache = new PreviewImages())
        for (int pass = 0; pass < 2; ++pass)
        using (var request = PreviewRequest.Stage(gif, root, pass == 0 ? worker : null, cache: cache))
        {
            var data = ReadSessionFile(request, "request.previewreq");
            Require(data.ContainsKey("image") && !data.ContainsKey("visualSource"), "a single-frame GIF never stages a duplicate");
        }
        Console.WriteLine("RAW fallback and media loading checks completed; see above for any unavailable WebP coverage.");
    }

    private static void CheckRawAndFont(string fixture, string root, string worker)
    {
        CheckMediaLoading(fixture, root, worker);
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
        CheckCatalogOnlyAndStoredMembers(fixture, root, worker);
        CheckLegacyStreams(fixture, root, worker);
    }

    private static byte[] Pack(Action<BinaryWriter> write)
    {
        using (var bytes = new MemoryStream())
        using (var writer = new BinaryWriter(bytes)) { write(writer); return bytes.ToArray(); }
    }

    private static void CheckCatalogOnlyAndStoredMembers(string fixture, string root, string worker)
    {
        string inner = Path.Combine(fixture, "inner.zip");
        using (var zip = new ZipArchive(File.Create(inner), ZipArchiveMode.Create))
        {
            AddPart(zip, "deeper.zip", "not opened");
            AddPart(zip, "../outside.txt", "never extract");
            AddPart(zip, "plain.txt", "read-only catalog");
        }
        string outer = Path.Combine(fixture, "outer.zip");
        using (var zip = new ZipArchive(File.Create(outer), ZipArchiveMode.Create))
        using (var input = File.OpenRead(inner))
        using (var output = zip.CreateEntry("container/inner.zip").Open()) input.CopyTo(output);
        string slot;
        using (var request = PreviewRequest.Stage(outer, root, worker))
        {
            var reply = ExtractEntry(request, 1, 0);
            slot = Path.Combine(root, (string)reply["previewRequest"]);
            var payload = ReadRequestDirectory(slot);
            var rows = (ArrayList)ObjectAt(payload,"overview")["entries"];
            Require(rows.Count == 3 && (string)At(rows,0)["name"] == "deeper.zip" &&
                !payload.ContainsKey("archiveEntry") && !(bool)payload["openable"] &&
                rows.Cast<Dictionary<string,object>>().All(row => !(bool)row["extractable"]), "nested catalog has no extraction capability");
            File.WriteAllText(Path.Combine(slot,"ready"), "");
            File.WriteAllText(Path.Combine(slot,"archive-entry.json"), "{\"revision\":1,\"index\":0}");
            request.CheckArchiveEntry(() => true);
            Require(!File.Exists(Path.Combine(slot,"archive-entry-result.json")) &&
                Directory.GetFiles(slot,"archive-item-*").Length == 0, "nested broker ignores injected entry command");
            File.Delete(Path.Combine(slot,"archive-entry.json")); // Not owned by this catalog-only session.
        }
        Require(!Directory.Exists(slot), "inner catalog removed on close");

        string tar = Path.Combine(fixture,"literal.tar");
        // Two identical literal names distinguish ordinal bytes from a glob/name lookup.
        using (var file = File.Create(tar))
        {
            Action<string,char,string> append = (name,kind,text) => {
                var b = new byte[512];
                Action<int,string> field = (i,v) => Encoding.ASCII.GetBytes(v).CopyTo(b,i);
                field(0,name); field(100,"0000644"); field(108,"0000000"); field(116,"0000000");
                field(124,Convert.ToString(text.Length,8).PadLeft(11,'0')); field(136,"00000000000");
                field(148,"        "); b[156]=(byte)kind;
                if (kind=='2') field(157,"elsewhere");
                field(257,"ustar\0" + "00");
                field(148,Convert.ToString(b.Sum(v => (int)v),8).PadLeft(6,'0')+"\0 ");
                file.Write(b,0,b.Length);
                var body = Encoding.ASCII.GetBytes(text); file.Write(body,0,body.Length);
                int pad=(512-body.Length%512)%512; file.Write(new byte[pad],0,pad);
            };
            append("./notes[1].txt",'0',"first"); append("./notes[1].txt",'0',"second");
            append("other.txt",'2',""); append("../outside.txt",'0',"unsafe");
            file.Write(new byte[1024],0,1024);
        }
        using (var request = PreviewRequest.Stage(tar, root, worker))
        {
            var reply = ExtractEntry(request,1,1);
            Require(File.ReadAllText(Path.Combine(Path.GetDirectoryName(request.RequestPath),(string)reply["asset"]))=="second" &&
                (string)ExtractEntry(request,2,2)["status"]=="invalid" && (string)ExtractEntry(request,3,3)["status"]=="invalid",
                "ustar ordinal picks only the intended regular member");
        }
        CheckNestedArchive(fixture,root,worker,new[] { tar },new[] { "overview" });

        string rar = Path.Combine(fixture,"stored.rar");
        byte[] content = Encoding.ASCII.GetBytes("stored member"), nameBytes = Encoding.UTF8.GetBytes("nested/notes[1].txt");
        uint crc = PreviewOverview.Crc(content,0,content.Length);
        foreach (bool rar5 in new[] { false, true })
        foreach (bool intact in new[] { true, false })
        {
            using (var f = new BinaryWriter(File.Create(rar)))
            {
                f.Write(new byte[] { 82,97,114,33,26,7,(byte)(rar5?1:0) });
                if (rar5)
                {
                    f.Write((byte)0);
                    Action<byte[]> block = fields => {
                        byte[] header = new[] { (byte)fields.Length }.Concat(fields).ToArray();
                        f.Write(PreviewOverview.Crc(header,0,header.Length)); f.Write(header);
                    };
                    block(new byte[] { 1,0,0 });
                    block(Pack(w => {
                        w.Write(new byte[] { 2,2,(byte)content.Length,4,(byte)content.Length,0 });
                        w.Write(intact?crc:~crc); w.Write(new byte[] { 0,0,(byte)nameBytes.Length }); w.Write(nameBytes);
                    }));
                    f.Write(content); block(new byte[] { 5,0,0 });
                }
                else
                {
                    Action<byte,ushort,byte[]> block = (kind,flags,fields) => {
                        byte[] header=Pack(w => { w.Write(kind); w.Write(flags); w.Write((ushort)(fields.Length+7)); w.Write(fields); });
                        f.Write((ushort)PreviewOverview.Crc(header,0,header.Length)); f.Write(header);
                    };
                    block(0x73,0,new byte[6]);
                    block(0x74,0x8000,Pack(w => {
                        w.Write(content.Length); w.Write(content.Length); w.Write((byte)2); w.Write(intact?crc:~crc);
                        w.Write(0); w.Write((byte)29); w.Write((byte)0x30); w.Write((ushort)nameBytes.Length); w.Write(0); w.Write(nameBytes);
                    }));
                    f.Write(content); block(0x7b,0,new byte[0]);
                }
            }
            using (var request = PreviewRequest.Stage(rar, root, worker))
            {
                var reply=ExtractEntry(request,1,0); string dir=Path.GetDirectoryName(request.RequestPath);
                Require(intact ? (string)reply["status"]=="ok" && File.ReadAllBytes(Path.Combine(dir,(string)reply["asset"])).SequenceEqual(content) :
                    (string)reply["status"]=="failed" && Directory.GetFiles(dir,"archive-item-*").Length==0,
                    "RAR stored member requires matching data CRC");
            }
        }
    }

    // Minimal v3 storage: one directory, up to three regular streams and one FAT.
    // Padding lives inside each stream, so the tiny fixtures don't need a MiniFAT.
    private static void CompoundFixture(string file, params KeyValuePair<string,byte[]>[] streams)
    {
        int fat = 1 + streams.Length*8;
        var b = new byte[(fat+2)*512];
        using (var w = new BinaryWriter(new MemoryStream(b)))
        {
            w.Write(new byte[] { 0xd0,0xcf,0x11,0xe0,0xa1,0xb1,0x1a,0xe1 });
            w.Seek(24,SeekOrigin.Begin);
            foreach (ushort x in new ushort[] { 62,3,65534,9,6 }) w.Write(x);
            w.Seek(44,SeekOrigin.Begin);
            foreach (int x in new[] { 1,0,0,4096,-2,0,-2,0,fat }) w.Write(x);
            for (int i=1;i<109;i++) w.Write(-1);
            for (int id=0;id<=streams.Length;id++)
            {
                int p=512+id*128;
                var name=Encoding.Unicode.GetBytes((id==0?"Root Entry":streams[id-1].Key)+"\0");
                w.Seek(p,SeekOrigin.Begin); w.Write(name); w.Seek(p+64,SeekOrigin.Begin);
                w.Write((ushort)name.Length); w.Write((byte)(id==0?5:2)); w.Write((byte)1);
                w.Write(-1); w.Write(id>0 && id<streams.Length?id+1:-1); w.Write(id==0?1:-1);
                w.Seek(p+116,SeekOrigin.Begin); w.Write(id==0?-2:(id-1)*8+1); w.Write(id==0?0L:4096L);
                if (id>0) streams[id-1].Value.CopyTo(b,(2+(id-1)*8)*512);
            }
            w.Seek((fat+1)*512,SeekOrigin.Begin);
            for (int i=0;i<128;i++) w.Write(i==fat?-3:i>fat?-1:i%8==0?-2:i+1);
        }
        File.WriteAllBytes(file,b);
    }

    private static void CheckLegacyStreams(string fixture,string root,string worker)
    {
        Func<string,byte[],KeyValuePair<string,byte[]>> stream=(name,b)=>new KeyValuePair<string,byte[]>(name,b);
        string doc=Path.Combine(fixture,"sample.doc"), xls=Path.Combine(fixture,"sample.xls"), ppt=Path.Combine(fixture,"sample.ppt");
        const string label="Legacy text";
        byte[] word=new byte[4096], chars=Encoding.Unicode.GetBytes(label+"\r");
        using (var w=new BinaryWriter(new MemoryStream(word)))
        {
            w.Write((ushort)0xa5ec); w.Write((ushort)0xc1); w.Seek(32,SeekOrigin.Begin); w.Write((ushort)14);
            w.Seek(62,SeekOrigin.Begin); w.Write((ushort)22); w.Seek(76,SeekOrigin.Begin); w.Write(chars.Length/2);
            w.Seek(152,SeekOrigin.Begin); w.Write((ushort)34); w.Seek(154+33*8,SeekOrigin.Begin); w.Write(0); w.Write(21);
            w.Seek(1024,SeekOrigin.Begin); w.Write(chars);
        }
        var table=Pack(w => { w.Write((byte)2); w.Write(16); w.Write(0); w.Write(chars.Length/2);
            w.Write((ushort)0); w.Write(1024); w.Write((ushort)0); });
        CompoundFixture(doc,stream("0Table",table),stream("WordDocument",word));
        Func<int,byte[],byte[]> record=(id,payload)=>Pack(w => { w.Write((ushort)id); w.Write((ushort)payload.Length); w.Write(payload); });
        var eof=record(10,new byte[0]); var bof=record(0x809,new byte[] { 0,6,5,0 });
        var bounds=Pack(w => { w.Write(bof.Length+4+12+eof.Length); w.Write(new byte[] { 0,0,4,0 }); w.Write(Encoding.ASCII.GetBytes("Grid")); });
        var workbook=Pack(w => { w.Write(bof); w.Write(record(0x85,bounds)); w.Write(eof);
            w.Write(record(0x809,new byte[] { 0,6,16,0 })); w.Write(record(0x204,Pack(v => {
                v.Write(new byte[6]); v.Write((ushort)label.Length); v.Write((byte)0); v.Write(Encoding.ASCII.GetBytes(label));
            }))); w.Write(eof); });
        CompoundFixture(xls,stream("Workbook",workbook));
        Func<int,int,byte[],byte[]> atom=(id,flags,payload)=>Pack(w => { w.Write((ushort)flags); w.Write((ushort)id);
            w.Write(payload.Length); w.Write(payload); });
        var document=atom(1000,15,atom(4080,15,atom(1011,0,BitConverter.GetBytes(2))));
        var slide=atom(1006,15,atom(4000,0,Encoding.Unicode.GetBytes(label)));
        var refs=atom(6002,0,Pack(w => { w.Write((2<<20)|1); w.Write(0); w.Write(document.Length); }));
        var edit=atom(4085,0,Pack(w => { w.Write(new byte[12]); w.Write(document.Length+slide.Length); w.Write(1); w.Write(new byte[8]); }));
        var user=atom(4086,0,Pack(w => { w.Write(20); w.Write(0xe391c05fu); w.Write(document.Length+slide.Length+refs.Length); w.Write(new byte[12]); }));
        CompoundFixture(ppt,stream("Current User",user),stream("PowerPoint Document",document.Concat(slide).Concat(refs).Concat(edit).ToArray()));
        var files=new[] { doc,xls,ppt };
        foreach (string path in files)
        using (var request=PreviewRequest.Stage(path,root,worker))
        {
            var data=ReadSessionFile(request,"request.previewreq"); string text=(string)data["body"];
            Require(text.Contains(label) && Encoding.UTF8.GetByteCount(text)<=PreviewEdit.TextLimit &&
                (string)data["bodyFormat"]=="office-markdown" && !data.ContainsKey("editable"), "read-only legacy "+Path.GetExtension(path));
        }
        CheckNestedArchive(fixture,root,worker,files,new[] { "body","officeSheets","officeSlides" });
        word[11]|=1;
        CompoundFixture(doc,stream("WordDocument",word));
        CompoundFixture(xls,stream("Workbook",bof.Concat(record(0x2f,new byte[8])).Concat(eof).ToArray()));
        BitConverter.GetBytes(0xf3d1c4dfu).CopyTo(user,12); CompoundFixture(ppt,stream("Current User",user));
        foreach (string path in files)
        {
            using (var request=PreviewRequest.Stage(path,root,worker))
                RequireNotice(ReadSessionFile(request,"request.previewreq"),"failed","office-protected");
            var corrupt=File.ReadAllBytes(path); int fat=BitConverter.ToInt32(corrupt,76);
            BitConverter.GetBytes(0).CopyTo(corrupt,(fat+1)*512); File.WriteAllBytes(path,corrupt);
            using (var request=PreviewRequest.Stage(path,root,worker))
                RequireNotice(ReadSessionFile(request,"request.previewreq"),"unsupported","office-legacy");
        }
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
        string fakeRunner = Path.Combine(dir, "FlashPeek.Runner.exe");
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
