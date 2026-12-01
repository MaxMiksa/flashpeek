using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Web.Script.Serialization;

internal static class PreviewSqlite
{
    private const int Tables = 128, Columns = 16, Rows = 200, Cell = 96, Label = 120;
    private const int RowBytes = 400 * 1024, IdentifierBytes = 4096, ValueBytes = 8 * 1024 * 1024;
    private static readonly UTF8Encoding Utf8 = new UTF8Encoding(false, true);
    private static readonly byte[] Magic = Encoding.ASCII.GetBytes("SQLite format 3\0");

    internal static bool Supports(string ext)
    {
        return ext == "sqlite" || ext == "sqlite3" || ext == "db";
    }

    internal sealed class Catalog
    {
        internal readonly string[] Names;
        internal readonly bool More;
        internal readonly string Source;
        internal readonly string[] Identifiers;

        internal Catalog(string path, List<string> ids, bool more)
        {
            Source = path;
            Identifiers = ids.ToArray();
            Names = ids.ConvertAll(s => Display(s, Label, true)).ToArray();
            More = more;
        }
    }

    internal static string Open(FileStream guard, string path, Func<bool> current, out Catalog catalog, out object first)
    {
        catalog = null;
        first = null;
        try
        {
            using (var db = new Reader(current))
            {
                if (!db.OpenFile(guard, path)) return "unsupported-type";
                Catalog result = db.List(path);
                object table = result.Names.Length == 0 ? null : db.Table(result.Identifiers[0]);
                db.Check();
                catalog = result;
                first = table;
                return null;
            }
        }
        catch (Exception) { return "sqlite-unavailable"; }
    }

    internal static object ReadTable(FileStream guard, string path, Catalog catalog, int index, Func<bool> current)
    {
        if (catalog == null || index < 0 || index >= catalog.Identifiers.Length ||
            !String.Equals(catalog.Source, path, StringComparison.Ordinal)) return null;
        try
        {
            using (var db = new Reader(current))
            {
                if (!db.OpenFile(guard, path)) return null;
                string id = catalog.Identifiers[index];
                // The caller may have acquired a fresh guard. Don't trust old schema classifications.
                if (!db.OrdinaryTables().Contains(id)) return null;
                object table = db.Table(id);
                db.Check();
                return table;
            }
        }
        catch (Exception) { return null; }
    }

    private static string Display(string s, int limit, bool clean)
    {
        if (s.Length > limit)
        {
            int end = limit - 1;
            if (Char.IsHighSurrogate(s[end - 1])) --end;
            s = s.Substring(0, end) + "\u2026";
        }
        if (clean)
        {
            char[] chars = s.ToCharArray();
            for (int i = 0; i < chars.Length; ++i)
                if (Char.IsControl(chars[i])) chars[i] = ' ';
            return new string(chars);
        }
        return s;
    }

    private static void Require(bool ok) { if (!ok) throw new InvalidDataException(); }
    private static string Quote(string id) { return "\"" + id.Replace("\"", "\"\"") + "\""; }
    private static byte[] Z(string s) { return Utf8.GetBytes(s + "\0"); }
    private static string Fold(string s)
    {
        char[] chars = s.ToCharArray();
        for (int i = 0; i < chars.Length; ++i)
            if (chars[i] >= 'A' && chars[i] <= 'Z') chars[i] = (char)(chars[i] + 32);
        return new string(chars);
    }

    [DllImport("kernel32.dll", ExactSpelling = true, CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern uint GetFileAttributesW(string path);

    private static string ImmutableUri(FileStream guard, string path)
    {
        // Ordinary absolute local paths only. Encode each segment, including literal %, # and ?;
        // never let the source name supply SQLite URI options or change the opened path.
        Require(path != null && path.Length >= 4 && path[1] == ':' && path[2] == '\\' &&
            ((path[0] >= 'A' && path[0] <= 'Z') || (path[0] >= 'a' && path[0] <= 'z')) &&
            path.IndexOf(':', 2) < 0 && Path.GetFullPath(path) == path);
        var uri = new StringBuilder("file:///");
        uri.Append(path, 0, 2);
        foreach (string part in path.Substring(3).Split('\\'))
        {
            Require(part.Length != 0 && !part.EndsWith(".", StringComparison.Ordinal) &&
                !part.EndsWith(" ", StringComparison.Ordinal) && part.IndexOfAny(Path.GetInvalidFileNameChars()) < 0);
            uri.Append('/').Append(Uri.EscapeDataString(part));
        }
        // A hard link or an 8.3 alias can have a different set of sibling names. A missing
        // journal beside the alias says nothing about a hot journal beside the original.
        PreviewEdit.Version version;
        Require(PreviewEdit.IsLocalHandle(guard, path, out version) && version.Links == 1);
        // File.Exists suppresses access errors. Only a definite FILE_NOT_FOUND is safe.
        // Reject even cold journals and empty WALs rather than guessing what needs recovery.
        foreach (string suffix in new string[] { "-journal", "-wal", "-shm" })
            Require(GetFileAttributesW(path + suffix) == UInt32.MaxValue && Marshal.GetLastWin32Error() == 2);
        return uri.Append("?mode=ro&immutable=1").ToString();
    }

    private sealed class Reader : IDisposable
    {
        private readonly Func<bool> current;
        private readonly Stopwatch clock = Stopwatch.StartNew();
        private readonly Native.Progress progress;
        private readonly Native.Authorize authorize;
        private IntPtr db;
        private long memoryBase;
        private bool stopped;
        private string pragma, argument, table;
        private HashSet<string> fields;

        internal Reader(Func<bool> current)
        {
            this.current = current;
            progress = Progress;
            authorize = Authorize;
        }

        private int Progress(IntPtr unused)
        {
            try
            {
                if (clock.ElapsedMilliseconds >= 2000 || (current != null && !current()) ||
                    (db != IntPtr.Zero && Native.memory_used() - memoryBase > 32L * 1024 * 1024)) stopped = true;
            }
            catch (Exception) { stopped = true; }
            return stopped ? 1 : 0;
        }
        internal void Check() { Require(Progress(IntPtr.Zero) == 0); }

        internal bool OpenFile(FileStream guard, string path)
        {
            Check();
            byte[] header = new byte[100];
            long pos = guard.Position;
            int used = 0;
            try
            {
                guard.Position = 0;
                while (used < header.Length)
                {
                    int n = guard.Read(header, used, header.Length - used);
                    if (n == 0) break;
                    used += n;
                }
            }
            finally { guard.Position = pos; }
            if (used < Magic.Length) return false;
            for (int i = 0; i < Magic.Length; ++i) if (header[i] != Magic[i]) return false;
            Require(used == header.Length && (header[18] == 1 || header[18] == 2) && header[19] == header[18]);
            int page = (header[16] << 8) | header[17];
            if (page == 1) page = 65536;
            Require(page >= 512 && (page & (page - 1)) == 0 && guard.Length % page == 0);
            string uri = ImmutableUri(guard, path);
            // Application guard excludes writers for this entire connection; immutable bypasses
            // SQLite recovery/locking entirely, including for a checkpointed, sidecar-free WAL DB.
            Require(IntPtr.Size == 8 && Native.libversion_number() >= 3037000); // PRAGMA table_list
            memoryBase = Native.memory_used();
            Require(Native.open_v2(Z(uri), out db, 1 | 0x40 | 0x40000, IntPtr.Zero) == 0); // RO | URI | PRIVATECACHE
            Require(Native.db_readonly(db, Z("main")) == 1);
            Configure();
            return true;
        }

        private void Configure()
        {
            // Even a read-only connection may spill a sorter. Fail closed on system builds
            // that cannot honor temp_store=MEMORY (or cannot report their compile options).
            Require(Native.compileoption_used(Z("TEMP_STORE=1")) != 0 || Native.compileoption_used(Z("TEMP_STORE=2")) != 0 ||
                Native.compileoption_used(Z("TEMP_STORE=3")) != 0);
            Native.progress_handler(db, 512, progress, IntPtr.Zero);
            Require(Native.enable_load_extension(db, 0) == 0);
            Config(1005, 0); // ENABLE_LOAD_EXTENSION
            Config(1003, 0); // ENABLE_TRIGGER
            Config(1015, 0); // ENABLE_VIEW
            Config(1010, 1); // DEFENSIVE
            Config(1013, 0); Config(1014, 0); // DQS_DML, DQS_DDL
            Config(1017, 0); // TRUSTED_SCHEMA
            Require(Native.drop_modules(db, IntPtr.Zero) == 0);
            Native.limit(db, 0, ValueBytes);   // LENGTH (also caps individual SQLite records)
            Native.limit(db, 1, 256 * 1024);   // SQL_LENGTH
            Native.limit(db, 2, 512);          // COLUMN
            Native.limit(db, 3, 48);           // EXPR_DEPTH
            Native.limit(db, 4, 8);            // COMPOUND_SELECT
            Native.limit(db, 5, 32768);        // VDBE_OP
            Native.limit(db, 6, 8);            // FUNCTION_ARG
            Native.limit(db, 7, 0);            // ATTACHED
            Native.limit(db, 11, 0);           // WORKER_THREADS
            Require(Native.set_authorizer(db, authorize, IntPtr.Zero) == 0);
            Setting("temp_store", "MEMORY");
            Setting("mmap_size", "0");
            Setting("cache_size", "-1024");
            Setting("query_only", "ON");
            Check();
        }

        private void Setting(string key, string value)
        {
            Policy(key, value, null, null);
            using (var s = Prepare("PRAGMA main." + key + "=" + value)) { while (s.Next()) { } }
        }

        private void Config(int op, int value)
        {
            int actual;
            Require(Native.db_config(db, op, value, out actual) == 0 && actual == value);
        }

        // Authorizer arguments are SQLite-owned, NUL-terminated UTF-8 identifiers.
        private static string Arg(IntPtr p)
        {
            if (p == IntPtr.Zero) return null;
            int n = 0;
            while (n <= IdentifierBytes && Marshal.ReadByte(p, n) != 0) ++n;
            Require(n <= IdentifierBytes);
            byte[] bytes = new byte[n];
            Marshal.Copy(p, bytes, 0, n);
            return Utf8.GetString(bytes);
        }

        private int Authorize(IntPtr unused, int op, IntPtr a, IntPtr b, IntPtr schema, IntPtr origin)
        {
            try
            {
                if (origin != IntPtr.Zero || stopped) return 1;
                if (op == 19 && pragma != null && Arg(schema) == "main" && Arg(a) == pragma &&
                    Arg(b) == argument) return 0; // PRAGMA
                if (table != null)
                {
                    if (op == 21) return 0; // SELECT
                    if (op == 20 && Arg(schema) == "main" && Arg(a) == table && fields.Contains(Arg(b))) return 0;
                    if (op == 31 && table != "sqlite_master")
                    {
                        string fn = Arg(b);
                        if (fn == "typeof" || fn == "length" || fn == "substr") return 0;
                    }
                }
            }
            catch (Exception) { }
            return 1; // SQLITE_DENY; also deny all nested SELECTs during metadata pragmas.
        }

        private void Policy(string p, string arg, string t, IEnumerable<string> cols)
        {
            pragma = p; argument = arg; table = t;
            fields = cols == null ? null : new HashSet<string>(cols, StringComparer.Ordinal);
        }

        internal HashSet<string> OrdinaryTables()
        {
            // table_list is compiled for the schema as a whole before it yields its first row.
            // Bound that work first with a forward scan, without requesting the stored DDL.
            Policy(null, null, "sqlite_master", new string[] { "name" });
            using (var s = Prepare("SELECT name FROM main.sqlite_master NOT INDEXED LIMIT 2049"))
            {
                int n = 0, total = 0;
                while (s.Next())
                {
                    int bytes = Native.column_bytes(s.Handle, 0);
                    Require(++n <= 2048 && bytes <= IdentifierBytes && (total += bytes) <= 512 * 1024);
                }
            }
            Policy("table_list", null, null, null);
            var ordinary = new HashSet<string>(StringComparer.Ordinal);
            var virtuals = new HashSet<string>(StringComparer.Ordinal);
            using (var s = Prepare("PRAGMA main.table_list"))
            {
                Require(s.Count >= 6);
                int entries = 0, units = 0;
                while (s.Next())
                {
                    string name = s.Id(1), kind = s.Text(2, 16);
                    units += name.Length;
                    Require(++entries <= 2048 && units <= 256 * 1024);
                    string folded = Fold(name);
                    if (kind == "virtual") virtuals.Add(folded);
                    else if (kind == "table" && !folded.StartsWith("sqlite_", StringComparison.Ordinal))
                        ordinary.Add(name);
                }
            }
            // Unregistered modules cannot identify their own shadow tables to SQLite. Reserve
            // their entire <vtable>_ namespace rather than expose an unclassified backing table.
            if (virtuals.Count != 0) ordinary.RemoveWhere(delegate(string name)
            {
                Check();
                string f = Fold(name);
                for (int i = f.IndexOf('_'); i >= 0; i = f.IndexOf('_', i + 1))
                    if (virtuals.Contains(f.Substring(0, i))) return true;
                return false;
            });
            return ordinary;
        }

        internal Catalog List(string path)
        {
            var ordinary = OrdinaryTables();
            var ids = new List<string>();
            bool more = false;
            Policy(null, null, "sqlite_master", new string[] { "name", "type" });
            using (var s = Prepare("SELECT name FROM main.sqlite_master NOT INDEXED WHERE type='table' ORDER BY name COLLATE BINARY"))
            {
                while (s.Next())
                {
                    string name = s.Id(0);
                    if (!ordinary.Contains(name)) continue;
                    if (ids.Count == Tables) { more = true; break; }
                    ids.Add(name);
                }
            }
            return new Catalog(path, ids, more);
        }

        internal object Table(string id)
        {
            var cols = new List<object>();
            var names = new List<string>();
            bool columnsLimited = false, rowsLimited = false;
            Policy("table_xinfo", id, null, null);
            using (var s = Prepare("PRAGMA main.table_xinfo(" + Quote(id) + ")"))
            {
                Require(s.Count >= 7);
                while (s.Next())
                {
                    // Hidden, VIRTUAL generated and STORED generated columns never enter the SELECT.
                    if (s.Int(6) != 0 || names.Count == Columns) { columnsLimited = true; continue; }
                    string name = s.Id(1);
                    names.Add(name);
                    cols.Add(new { name = Display(name, Label, true), type = Display(s.Prefix(2, Label), Label, true) });
                }
            }
            Require(names.Count > 0);
            var terms = new List<string>();
            foreach (string name in names)
            {
                string c = "t." + Quote(name);
                // BLOB data never crosses interop. Slice TEXT as database-encoded bytes first:
                // unlike substr(TEXT), this preserves embedded NULs. 388 bytes suffice for >96
                // UTF-16 units in all SQLite encodings; discard any partial trailing code point.
                terms.Add("CASE typeof(" + c + ") WHEN 'blob' THEN length(" + c +
                    ") WHEN 'text' THEN CAST(substr(CAST(" + c + " AS BLOB),1,388) AS TEXT) ELSE CAST(" + c + " AS TEXT) END");
            }
            Policy(null, null, id, names);
            var rows = new List<object[]>();
            int used = 2; // JSON array brackets, plus a comma between successive serialized rows
            var json = new JavaScriptSerializer();
            string scan = " FROM main." + Quote(id) + " AS t NOT INDEXED";
            string limit = Rows.ToString(CultureInfo.InvariantCulture);
            using (var s = Prepare("SELECT " + String.Join(",", terms) + scan + " LIMIT " + limit))
            {
                Require(s.Count == names.Count);
                while (s.Next())
                {
                    var row = new object[names.Count];
                    for (int i = 0; i < row.Length; ++i)
                    {
                        switch (Native.column_type(s.Handle, i))
                        {
                            case 1: row[i] = Native.column_int64(s.Handle, i); break; // length(BLOB) only
                            case 3: row[i] = Display(s.Prefix(i, Cell), Cell, false); break;
                            case 5: break;
                            default: throw new InvalidDataException();
                        }
                    }
                    int cost = Encoding.UTF8.GetByteCount(json.Serialize(row)) + (rows.Count == 0 ? 0 : 1);
                    if (cost > RowBytes - used) { rowsLimited = true; break; }
                    rows.Add(row);
                    used += cost;
                }
            }
            if (rows.Count == Rows)
            {
                // Detect a following row without evaluating any of its cell values.
                Policy(null, null, id, new[] { "" });
                using (var s = Prepare("SELECT 1" + scan + " LIMIT 1 OFFSET " + limit)) rowsLimited = s.Next();
            }
            return new { columns = cols, rows = rows, rowsLimited = rowsLimited, columnsLimited = columnsLimited };
        }

        private Statement Prepare(string sql)
        {
            Check();
            IntPtr handle;
            byte[] bytes = Z(sql);
            Require(Native.prepare_v3(db, bytes, bytes.Length - 1, 4, out handle, IntPtr.Zero) == 0); // NO_VTAB
            return new Statement(this, handle);
        }

        public void Dispose()
        {
            if (db != IntPtr.Zero) { Native.close_v2(db); db = IntPtr.Zero; }
            GC.KeepAlive(authorize);
            GC.KeepAlive(progress);
        }
    }

    private sealed class Statement : IDisposable
    {
        private readonly Reader owner;
        internal readonly IntPtr Handle;
        internal Statement(Reader owner, IntPtr handle) { this.owner = owner; Handle = handle; }
        internal int Count { get { return Native.column_count(Handle); } }
        internal bool Next()
        {
            owner.Check();
            int rc = Native.step(Handle);
            Require(rc == 100 || rc == 101);
            return rc == 100;
        }
        internal int Int(int i) { return Native.column_int(Handle, i); }
        internal string Id(int i)
        {
            string s = Text(i, IdentifierBytes);
            Require(s.IndexOf('\0') < 0);
            return s;
        }
        internal string Text(int i, int maxBytes)
        {
            IntPtr p = Native.column_text(Handle, i);
            int n = Native.column_bytes(Handle, i);
            Require(p != IntPtr.Zero && n <= maxBytes);
            byte[] bytes = new byte[n];
            Marshal.Copy(p, bytes, 0, n);
            return Utf8.GetString(bytes);
        }
        internal string Prefix(int i, int limit)
        {
            IntPtr p = Native.column_text16(Handle, i);
            int n = Native.column_bytes16(Handle, i);
            Require(p != IntPtr.Zero && n % 2 == 0);
            string s = Marshal.PtrToStringUni(p, Math.Min(n / 2, limit + 1));
            // Ill-formed SQLite TEXT is possible. Don't return lone surrogates to a JSON renderer.
            for (int j = 0; j < s.Length; ++j)
            {
                if (!Char.IsSurrogate(s[j])) continue;
                if (j + 1 < s.Length && Char.IsSurrogatePair(s, j)) { ++j; continue; }
                s = s.Remove(j, 1).Insert(j, "\ufffd");
            }
            return s;
        }
        public void Dispose() { Native.finalize(Handle); }
    }

    // Bind exports on the absolute System32 module, never by basename (including on subsequent
    // calls). The module and callbacks remain rooted for their respective native lifetimes.
    // All delegates use the unified Windows x64 ABI, including the int,int* db_config overload.
    private static class Native
    {
        static Native() { } // Do not load SQLite before a file has passed the magic check.
        [DllImport("kernel32.dll", ExactSpelling = true, CharSet = CharSet.Unicode)]
        private static extern IntPtr LoadLibraryExW(string name, IntPtr file, uint flags);
        [DllImport("kernel32.dll", ExactSpelling = true, CharSet = CharSet.Ansi)]
        private static extern IntPtr GetProcAddress(IntPtr module, string name);
        private static readonly IntPtr Module = LoadLibraryExW(Path.Combine(Environment.SystemDirectory, "winsqlite3.dll"),
            IntPtr.Zero, 0x800); // LOAD_LIBRARY_SEARCH_SYSTEM32
        private static T Bind<T>(string name) where T : class
        {
            Require(Module != IntPtr.Zero);
            IntPtr proc = GetProcAddress(Module, "sqlite3_" + name);
            Require(proc != IntPtr.Zero);
            return (T)(object)Marshal.GetDelegateForFunctionPointer(proc, typeof(T));
        }
        internal delegate int Progress(IntPtr ctx);
        internal delegate int Authorize(IntPtr ctx, int op, IntPtr a, IntPtr b, IntPtr schema, IntPtr origin);
        internal delegate int Version();
        internal delegate int Option(byte[] name);
        internal delegate long Memory();
        internal delegate int OpenDb(byte[] uri, out IntPtr db, int flags, IntPtr vfs);
        internal delegate int DbName(IntPtr db, byte[] name);
        internal delegate int Config(IntPtr db, int op, int val, out int actual);
        internal delegate int Drop(IntPtr db, IntPtr keep);
        internal delegate int Limit(IntPtr db, int id, int val);
        internal delegate void SetProgress(IntPtr db, int ops, Progress cb, IntPtr ctx);
        internal delegate int SetAuth(IntPtr db, Authorize cb, IntPtr ctx);
        internal delegate int Prepare(IntPtr db, byte[] sql, int n, uint flags, out IntPtr stmt, IntPtr tail);
        internal delegate int Unary(IntPtr handle);
        internal delegate int ColInt(IntPtr stmt, int i);
        internal delegate long ColLong(IntPtr stmt, int i);
        internal delegate IntPtr ColPtr(IntPtr stmt, int i);
        internal static readonly Version libversion_number = Bind<Version>("libversion_number");
        internal static readonly Option compileoption_used = Bind<Option>("compileoption_used");
        internal static readonly Memory memory_used = Bind<Memory>("memory_used");
        internal static readonly OpenDb open_v2 = Bind<OpenDb>("open_v2");
        internal static readonly DbName db_readonly = Bind<DbName>("db_readonly");
        internal static readonly Config db_config = Bind<Config>("db_config");
        internal static readonly Drop drop_modules = Bind<Drop>("drop_modules");
        internal static readonly Limit limit = Bind<Limit>("limit");
        internal static readonly SetProgress progress_handler = Bind<SetProgress>("progress_handler");
        internal static readonly SetAuth set_authorizer = Bind<SetAuth>("set_authorizer");
        internal static readonly ColInt enable_load_extension = Bind<ColInt>("enable_load_extension");
        internal static readonly Prepare prepare_v3 = Bind<Prepare>("prepare_v3");
        internal static readonly Unary close_v2 = Bind<Unary>("close_v2"), step = Bind<Unary>("step"),
            finalize = Bind<Unary>("finalize"), column_count = Bind<Unary>("column_count");
        internal static readonly ColInt column_type = Bind<ColInt>("column_type"), column_int = Bind<ColInt>("column_int"),
            column_bytes = Bind<ColInt>("column_bytes"), column_bytes16 = Bind<ColInt>("column_bytes16");
        internal static readonly ColLong column_int64 = Bind<ColLong>("column_int64");
        internal static readonly ColPtr column_text = Bind<ColPtr>("column_text"), column_text16 = Bind<ColPtr>("column_text16");
    }
}
