using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text;
using System.Xml;
using System.Xml.Linq;

internal sealed partial class PreviewOffice
{
    private const int PartLimit = 4 * 1024 * 1024, PackageXmlLimit = 16 * 1024 * 1024, DepthLimit = 64;
    private const string Legacy = "office-legacy", Protected = "office-protected";
    private readonly Dictionary<string, Part> parts = new Dictionary<string, Part>(StringComparer.Ordinal);
    private readonly Func<bool> current;
    private readonly Stopwatch clock;
    private readonly bool zh;
    private readonly Markdown output = new Markdown();
    private readonly List<object> slideHints = new List<object>(), sheetHints = new List<object>(), images = new List<object>();
    private readonly Func<Stream, string, Func<bool>, object> stageImage;
    private readonly Stopwatch imageClock = Stopwatch.StartNew();
    private readonly Dictionary<string, string> imageNames = new Dictionary<string, string>(StringComparer.Ordinal);
    private int imageBudget = 16 * 1024 * 1024, imageAttempts, cellHintBudget = 2800;
    private bool readingOutline;
    private int remaining = PackageXmlLimit;
    // Null is the v1 complete projection. A window is new for every operation:
    // no decoder, inflated ZIP entry or user-supplied path crosses requests.
    internal sealed class Window
    {
        internal readonly int Index;
        internal readonly bool First;
        internal readonly List<string> Names = new List<string>();
        internal bool More, FullDeck;
        internal Func<byte[], int, int, object> FirstFrame;
        internal CatalogItem[] Catalog;
        internal Window(int index, bool first) { Index = index; First = first; }
    }
    private Window window;
    internal struct CatalogItem
    {
        internal string Name;
        internal long Size, Packed;
        internal uint Crc;
    }

    private sealed class XmlLimit : IOException { }
    private struct Part { internal ZipArchiveEntry Entry; internal uint Crc; }

    internal static bool Supports(string ext)
    {
        return ext == "docx" || ext == "xlsx" || ext == "pptx" || ext == "doc" || ext == "xls" || ext == "ppt";
    }

    internal static string Read(Stream file, string ext, bool zh, Func<bool> current, Dictionary<string, object> data,
        Func<Stream, string, Func<bool>, object> stageImage = null, Func<byte[], string> stageFrame = null, Window window = null)
    {
        if (!current()) throw new TimeoutException();
        bool legacy = ext == "doc" || ext == "xls" || ext == "ppt";
        byte[] magic = new byte[8], compound = { 0xd0, 0xcf, 0x11, 0xe0, 0xa1, 0xb1, 0x1a, 0xe1 };
        if (PreviewRequest.Read(file, magic) != magic.Length)
        {
            if (legacy) return Legacy;
            throw new InvalidDataException();
        }
        // Password-encrypted Open XML uses an OLE compound wrapper, not an OOXML ZIP.
        var clock = Stopwatch.StartNew();
        if (legacy)
        {
            if (!magic.SequenceEqual(compound)) return Legacy;
            var office = new PreviewOffice(zh, current, clock);
            try
            {
                var storage = new Compound(file, office);
                if (storage.Has("EncryptedPackage") || storage.Has("EncryptionInfo")) return Protected;
                string failure = ext == "doc" ? office.BinaryWord(storage) :
                    ext == "xls" ? office.BinaryExcel(storage) : office.BinarySlides(storage);
                if (failure != null) return failure;
            }
            catch (InvalidDataException) { return Legacy; } // Never publish partial text from a malformed stream.
            catch (NotSupportedException) { return Legacy; }
            if (!current()) throw new TimeoutException();
            office.Finish(ext, data);
            return null;
        }
        if (magic.SequenceEqual(compound)) return Protected;
        if (magic[0] != 'P' || magic[1] != 'K' || magic[2] != 3 || magic[3] != 4) throw new InvalidDataException();
        var checksums = new List<uint>();
        var flags = PreviewOverview.CentralDirectory(file, () => current() && clock.ElapsedMilliseconds < 3500, checksums);
        if (flags.Any(flag => (flag & 1) != 0)) return Protected;
        file.Position = 0;
        if (!current()) throw new TimeoutException();
        using (var zip = new ZipArchive(file, ZipArchiveMode.Read, true))
        {
            if (zip.Entries.Count != flags.Count) throw new InvalidDataException();
            var office = new PreviewOffice(zip, checksums, zh, current, clock, stageImage,
                window != null && window.FullDeck ? null : window);
            office.stageFrame = stageFrame;
            office.firstFrame = window == null ? null : window.FirstFrame;
            try
            {
                if (ext == "docx") office.Word();
                else if (ext == "xlsx") office.Excel();
                else office.PowerPoint();
            }
            catch (XmlLimit)
            {
                if (office.window != null) return "office-limit"; // Never publish an unchecked prefix.
                if (office.output.Empty) return "office-limit";
                office.output.Truncated = true;
            }
            if (!current()) throw new TimeoutException();
            office.Finish(ext, data);
            return null;
        }
    }

    private void Finish(string ext, Dictionary<string, object> data)
    {
        if (output.Empty) output.Add(Local("No previewable text.", "没有可预览的文本内容。"));
        data["body"] = output.ToString();
        data["bodyFormat"] = "office-markdown";
        data["truncated"] = output.Truncated;
        if (ext.StartsWith("ppt", StringComparison.Ordinal)) data["officeSlides"] = slideHints;
        if (ext.StartsWith("xls", StringComparison.Ordinal)) data["officeSheets"] = sheetHints;
        if (images.Count > 0) data["officeImages"] = images;
    }

    private PreviewOffice(bool zh, Func<bool> current, Stopwatch clock)
    {
        this.zh = zh; this.current = current; this.clock = clock;
    }

    private PreviewOffice(ZipArchive zip, List<uint> checksums, bool zh, Func<bool> current, Stopwatch clock,
        Func<Stream, string, Func<bool>, object> stageImage, Window window) : this(zh,current,clock)
    {
        this.stageImage = stageImage;
        this.window = window;
        if (window != null)
        {
            if (window.First) window.Catalog = new CatalogItem[zip.Entries.Count];
            else if (window.Catalog == null || window.Catalog.Length != zip.Entries.Count)
                throw new InvalidDataException("Changed Office catalog.");
        }
        for (int i = 0; i < zip.Entries.Count; i++)
        {
            VerifyTime();
            var entry = zip.Entries[i];
            // A producer may rewrite in place and restore the file timestamp.
            // In addition to the OS version check, bind every projected part
            // to the original bounded, ordered ZIP catalog and content CRCs.
            if (window != null)
            {
                if (window.First) window.Catalog[i] = new CatalogItem { Name = entry.FullName,
                    Size = entry.Length, Packed = entry.CompressedLength, Crc = checksums[i] };
                else
                {
                    var expected = window.Catalog[i];
                    if (entry.FullName != expected.Name || entry.Length != expected.Size ||
                        entry.CompressedLength != expected.Packed || checksums[i] != expected.Crc)
                        throw new InvalidDataException("Changed Office catalog.");
                }
            }
            if (parts.ContainsKey(entry.FullName)) throw new InvalidDataException("Duplicate Office package part.");
            parts.Add(entry.FullName, new Part { Entry = entry, Crc = checksums[i] });
        }
    }

    private void VerifyTime()
    {
        if (!current() || clock.ElapsedMilliseconds >= 3500 || renderTime.IsRunning && renderTime.ElapsedMilliseconds >= 4200) throw new TimeoutException();
    }

    private void Xml(string path, string local, XNamespace ns, Action<XmlReader> visit)
    {
        VerifyTime();
        Part part;
        if (!parts.TryGetValue(path, out part)) throw new InvalidDataException("Missing Office package part.");
        using (var stream = new XmlStream(this, part))
        using (var reader = XmlReader.Create(stream, new XmlReaderSettings {
            DtdProcessing = DtdProcessing.Prohibit, XmlResolver = null,
            MaxCharactersInDocument = PartLimit + 1, MaxCharactersFromEntities = 1024,
            IgnoreComments = true, IgnoreProcessingInstructions = true
        }))
        {
            if (reader.MoveToContent() != XmlNodeType.Element || !Is(reader, local, ns))
                throw new InvalidDataException("Unexpected Office part root.");
            visit(reader);
            // Stopping projection at the display limit must not skip trailing
            // XML or the end-of-stream CRC check, even for a v1 snapshot.
            while (Next(reader)) { }
        }
    }

    private static readonly XNamespace W = "http://schemas.openxmlformats.org/wordprocessingml/2006/main";
    private static readonly XNamespace S = "http://schemas.openxmlformats.org/spreadsheetml/2006/main";
    private static readonly XNamespace P = "http://schemas.openxmlformats.org/presentationml/2006/main";
    private static readonly XNamespace A = "http://schemas.openxmlformats.org/drawingml/2006/main";
    private static readonly XNamespace R = "http://schemas.openxmlformats.org/officeDocument/2006/relationships";
    private static readonly XNamespace Rel = "http://schemas.openxmlformats.org/package/2006/relationships";
    private const string Strict = "http://purl.oclc.org/ooxml/";

    private static string Namespace(string value)
    {
        if (value == Strict + "wordprocessingml/main") return W.NamespaceName;
        if (value == Strict + "spreadsheetml/main") return S.NamespaceName;
        if (value == Strict + "presentationml/main") return P.NamespaceName;
        if (value == Strict + "drawingml/main") return A.NamespaceName;
        if (value == Strict + "officeDocument/relationships") return R.NamespaceName;
        return value;
    }

    private static bool Is(XmlReader reader, string local, XNamespace ns)
    {
        return reader.LocalName == local && Namespace(reader.NamespaceURI) == ns.NamespaceName;
    }

    private bool Next(XmlReader reader)
    {
        VerifyTime();
        if (!reader.Read()) return false;
        if (reader.Depth > DepthLimit) throw new XmlLimit();
        return true;
    }

    // Call on a start element. Visitors may consume a child, or leave it for the
    // iterator to skip without allocating a tree for the rest of the document.
    private void Children(XmlReader reader, Action<XmlReader> visit)
    {
        if (reader.IsEmptyElement) return;
        int depth = reader.Depth;
        while ((!output.Full || readingOutline || window != null) && Next(reader) && reader.Depth > depth)
            if (reader.Depth == depth + 1 && reader.NodeType == XmlNodeType.Element) visit(reader);
    }

    // Materialize only the block being projected (e.g. one paragraph or one cell).
    private XElement Element(XmlReader reader)
    {
        var element = new XElement(XName.Get(reader.LocalName, Namespace(reader.NamespaceURI)));
        if (reader.MoveToFirstAttribute())
        {
            do
            {
                if (reader.NamespaceURI != "http://www.w3.org/2000/xmlns/")
                {
                    XName name = XName.Get(reader.LocalName, Namespace(reader.NamespaceURI));
                    if (element.Attribute(name) != null) throw new InvalidDataException("Duplicate attribute.");
                    element.Add(new XAttribute(name, reader.Value));
                }
            } while (reader.MoveToNextAttribute());
            reader.MoveToElement();
        }
        if (reader.IsEmptyElement) return element;
        int depth = reader.Depth;
        while (Next(reader) && reader.Depth > depth)
        {
            if (reader.NodeType == XmlNodeType.Element) element.Add(Element(reader));
            else if (reader.NodeType == XmlNodeType.Text || reader.NodeType == XmlNodeType.CDATA ||
                     reader.NodeType == XmlNodeType.Whitespace || reader.NodeType == XmlNodeType.SignificantWhitespace)
                element.Add(reader.Value);
        }
        return element;
    }

    private sealed class XmlStream : Stream
    {
        private readonly PreviewOffice office;
        private readonly Stream input;
        private readonly long expected;
        private readonly uint expectedCrc;
        private uint crc = UInt32.MaxValue;
        private int read;
        internal XmlStream(PreviewOffice office, Part part)
        {
            this.office = office;
            expected = part.Entry.Length;
            expectedCrc = part.Crc;
            input = part.Entry.Open();
        }

        public override int Read(byte[] buffer, int offset, int count)
        {
            if (count == 0) return 0;
            office.VerifyTime();
            int available = Math.Min(PartLimit - read, office.remaining);
            if (available == 0)
            {
                if (read < expected) throw new XmlLimit();
                // A one-byte probe detects forged uncompressed sizes without allocating
                // or consuming the unbounded expansion.
                if (read != expected || input.ReadByte() != -1 || ~crc != expectedCrc) throw new InvalidDataException();
                return 0;
            }
            int got = input.Read(buffer, offset, Math.Min(count, available));
            read += got;
            office.remaining -= got;
            if (read > expected || got == 0 && (read != expected || ~crc != expectedCrc))
                throw new InvalidDataException("Office part size or checksum mismatch.");
            crc = PreviewOverview.UpdateCrc(crc, buffer, offset, got);
            return got;
        }

        protected override void Dispose(bool disposing) { if (disposing) input.Dispose(); base.Dispose(disposing); }
        public override bool CanRead { get { return true; } }
        public override bool CanSeek { get { return false; } }
        public override bool CanWrite { get { return false; } }
        public override long Length { get { throw new NotSupportedException(); } }
        public override long Position { get { throw new NotSupportedException(); } set { throw new NotSupportedException(); } }
        public override void Flush() { throw new NotSupportedException(); }
        public override long Seek(long offset, SeekOrigin origin) { throw new NotSupportedException(); }
        public override void SetLength(long value) { throw new NotSupportedException(); }
        public override void Write(byte[] buffer, int offset, int count) { throw new NotSupportedException(); }
    }

    private sealed class Relationship { internal string Type, Target; }

    private Dictionary<string, Relationship> Relationships(string part)
    {
        var result = new Dictionary<string, Relationship>(StringComparer.Ordinal);
        int slash = part.LastIndexOf('/');
        string directory = part.Substring(0, slash + 1);
        Xml(directory + "_rels/" + part.Substring(slash + 1) + ".rels", "Relationships", Rel, xml =>
            Children(xml, x => {
                if (!Is(x, "Relationship", Rel)) return;
                string id = x.GetAttribute("Id"), type = x.GetAttribute("Type"), target = x.GetAttribute("Target");
                if (String.IsNullOrEmpty(id) || String.IsNullOrEmpty(type) || result.ContainsKey(id))
                    throw new InvalidDataException("Invalid Office relationship.");
                if (result.Count >= 8192) throw new XmlLimit();
                int last = type.LastIndexOf('/');
                string family = last > 0 ? type.Substring(0, last) : "";
                result.Add(id, new Relationship {
                    Type = Namespace(family) == R.NamespaceName ? type.Substring(last + 1) : "",
                    Target = (x.GetAttribute("TargetMode") ?? "Internal") == "Internal" ?
                        LocalPart(directory, target) : null
                });
            }));
        return result;
    }

    private static string LocalPart(string directory, string target)
    {
        if (String.IsNullOrEmpty(target) || target.Length > 1024) return null;
        string path = Uri.UnescapeDataString(target);
        if (path.IndexOfAny(new[] { '\\', ':', '#', '?', '\0' }) >= 0 || path.StartsWith("//", StringComparison.Ordinal)) return null;
        var names = new List<string>();
        foreach (string segment in (path[0] == '/' ? path.Substring(1) : directory + path).Split('/'))
        {
            if (segment.Length == 0 || segment == ".") return null;
            if (segment == "..")
            {
                if (names.Count == 0) return null;
                names.RemoveAt(names.Count - 1);
            }
            else names.Add(segment);
        }
        return String.Join("/", names);
    }

    private static string Id(XmlReader reader)
    {
        var id = reader.GetAttribute("id", R.NamespaceName) ??
            reader.GetAttribute("id", Strict + "officeDocument/relationships");
        if (String.IsNullOrEmpty(id)) throw new InvalidDataException("Missing Office relationship ID.");
        return id;
    }

    private static Relationship Target(Dictionary<string, Relationship> relationships, string id, string prefix)
    {
        Relationship resource;
        if (!relationships.TryGetValue(id, out resource) || resource.Target == null ||
            !resource.Target.StartsWith(prefix, StringComparison.Ordinal) ||
            !resource.Target.EndsWith(".xml", StringComparison.OrdinalIgnoreCase))
            throw new InvalidDataException("Unavailable Office package part.");
        return resource;
    }

    private string Local(string en, string cn) { return zh ? cn : en; }

    private static string PlainHint(string value, int limit)
    {
        if (value == null) return "";
        int n = Math.Min(value.Length, limit);
        if (n != 0 && n < value.Length && Char.IsHighSurrogate(value[n - 1])) --n;
        var result = new StringBuilder(n);
        for (int i = 0; i < n; ++i)
        {
            char c = value[i];
            result.Append(Char.IsWhiteSpace(c) || Char.IsControl(c) ||
                Char.GetUnicodeCategory(c) == UnicodeCategory.Format ? ' ' : c);
        }
        return result.ToString().Trim();
    }

    private sealed class Markdown
    {
        private readonly StringBuilder body = new StringBuilder();
        private int bytes, lines = 1, column;
        internal bool Truncated, Full;
        internal bool Empty { get { return body.Length == 0; } }

        internal void Add(string value)
        {
            if (Full) return;
            int size = Encoding.UTF8.GetByteCount(value);
            if (size > PreviewEdit.TextLimit - bytes) { Truncated = Full = true; return; }
            int nextLines = lines, nextColumn = column;
            foreach (char c in value)
            {
                if (c == '\n') { ++nextLines; nextColumn = 0; }
                else if (++nextColumn > PreviewEdit.ColumnLimit) { Truncated = Full = true; return; }
            }
            if (nextLines > PreviewEdit.LineLimit) { Truncated = Full = true; return; }
            body.Append(value);
            bytes += size; lines = nextLines; column = nextColumn;
        }

        internal string Text(string value, int limit = 3500)
        {
            int n = Math.Min(value.Length, limit);
            if (n < value.Length && Char.IsHighSurrogate(value[n - 1])) --n;
            var text = new StringBuilder(n);
            for (int i = 0; i < n; i++)
            {
                char c = value[i];
                if (Char.IsWhiteSpace(c)) c = ' ';
                else if (Char.IsControl(c) || Char.GetUnicodeCategory(c) == UnicodeCategory.Format) c = '\ufffd';
                if (c >= '!' && c <= '~' && !Char.IsLetterOrDigit(c)) text.Append('\\');
                text.Append(c);
            }
            if (n < value.Length) { Truncated = true; text.Append('…'); }
            return text.ToString().Trim();
        }

        internal void Table(string[] heading, IEnumerable<string[]> rows)
        {
            Add(Row(heading) + Row(Enumerable.Repeat("---", heading.Length)));
            foreach (var values in rows)
            {
                Add(Row(values));
                if (Full) return;
            }
            Add("\n");
        }

        private static string Row(IEnumerable<string> cells) { return "| " + String.Join(" | ", cells) + " |\n"; }
        public override string ToString() { return body.ToString().TrimEnd(); }
    }
}
