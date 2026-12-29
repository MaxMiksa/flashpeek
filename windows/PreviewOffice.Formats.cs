using System;
using System.Collections.Generic;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text;
using System.Xml;
using System.Xml.Linq;

internal sealed partial class PreviewOffice
{
    private const int RowLimit = 120, ColumnLimit = 24, SheetLimit = 16, SlideLimit = 150;
    private const int ExcelColumns = 64, ExcelCellText = 120;
    private const int SheetWindowRows = 32, SheetWindows = 1024;

    private void Word()
    {
        const string document = "word/document.xml";
        Dictionary<string, Relationship> relationships = null;
        if (stageImage != null && parts.ContainsKey("word/_rels/document.xml.rels"))
        {
            try { relationships = Relationships(document); }
            catch (InvalidDataException) { if (window != null) throw; }
            catch (System.Xml.XmlException) { if (window != null) throw; }
        }
        bool body = false, list = false;
        Xml(document, "document", W, xml => Children(xml, part => {
            if (!Is(part, "body", W)) return;
            if (body) throw new InvalidDataException("Multiple Word bodies.");
            body = true;
            Children(part, block => {
                if (Is(block, "p", W))
                {
                    if (!WordUnit(false)) { ScanWordImages(block, relationships); return; }
                    XElement para = Element(block), properties = para.Element(W + "pPr");
                    string text = output.Text(WordText(para));
                    if (text.Length == 0)
                    {
                        WordImages(para, relationships);
                        return;
                    }
                    XElement num = properties == null ? null : properties.Element(W + "numPr");
                    bool item = num != null && Val(num, "numId") != "0";
                    if (item)
                    {
                        int level;
                        Int32.TryParse(Val(num, "ilvl"), out level);
                        output.Add(new string(' ', 2 * Math.Min(3, Math.Max(0, level))) + "- " + text + "\n");
                    }
                    else
                    {
                        if (list) output.Add("\n");
                        int heading = WordHeading(properties);
                        output.Add((heading == 0 ? "" : new string('#', heading) + " ") + text + "\n\n");
                    }
                    list = item;
                    WordImages(para, relationships);
                }
                else if (Is(block, "tbl", W))
                {
                    if (list) output.Add("\n");
                    list = false;
                    WordTable(block, relationships);
                }
            });
        }));
        if (!body) throw new InvalidDataException("Missing Word body.");
        if (window != null)
        {
            if (window.Index > docChunk) throw new InvalidDataException("Missing document chunk.");
            window.More = window.Index < Math.Min(docChunk, DocChunkLimit);
            if (window.First)
                for (int i = 1; i <= Math.Min(docChunk, DocChunkLimit); ++i)
                    window.Names.Add(Local("Section " + i, "第 " + i + " 节"));
        }
    }

    private void WordTable(XmlReader table, Dictionary<string, Relationship> relationships)
    {
        var rows = new List<string[]>();
        int width = 0;
        Children(table, row => {
            if (!Is(row, "tr", W)) return;
            bool selected = WordUnit(false);
            if (rows.Count >= 240) { output.Truncated = true; return; }
            var values = new List<string>();
            int col = 0;
            Children(row, cell => {
                if (!Is(cell, "tc", W)) return;
                if (++col > ColumnLimit) { output.Truncated = true; return; }
                if (!selected) { ScanWordImages(cell, relationships); return; }
                var cellBody = Element(cell);
                values.Add(output.Text(String.Join(" ", cellBody.Descendants(W + "p").Select(WordText)), 120));
                WordImages(cellBody, relationships);
            });
            if (values.Count == 0) return;
            width = Math.Max(width, values.Count);
            rows.Add(values.ToArray());
        });
        if (rows.Count == 0) return;
        for (int i = 0; i < rows.Count; i++)
        {
            var padded = rows[i];
            Array.Resize(ref padded, width);
            rows[i] = padded;
        }
        // Word doesn't require a header row; keep every source row as data.
        output.Table(Enumerable.Range(1, width).Select(n => n.ToString(CultureInfo.InvariantCulture)).ToArray(), rows);
    }

    private static int WordHeading(XElement properties)
    {
        if (properties == null) return 0;
        int level;
        var style = Val(properties, "pStyle") ?? "";
        if (style.Equals("Title", StringComparison.OrdinalIgnoreCase)) return 1;
        if (style.StartsWith("Heading", StringComparison.OrdinalIgnoreCase) &&
            Int32.TryParse(style.Substring(7), out level) && level >= 1 && level <= 9) return Math.Min(6, level);
        if (Int32.TryParse(Val(properties, "outlineLvl"), out level) && level >= 0 && level < 9) return Math.Min(6, level + 1);
        return 0;
    }

    private static string Val(XElement parent, string name)
    {
        var child = parent.Element(W + name);
        return child == null ? null : (string)child.Attribute(W + "val");
    }

    private static string WordText(XElement para)
    {
        var text = new StringBuilder();
        foreach (var x in para.Descendants())
        {
            if (x.Name == W + "t") text.Append(x.Value);
            else if (x.Name == W + "tab" || x.Name == W + "br" || x.Name == W + "cr") text.Append(' ');
        }
        return text.ToString();
    }

    private sealed class Sheet
    {
        internal string Name, Id;
        internal int Rows, Columns;
        internal int RowOffset, VisibleRows = RowLimit;
        internal readonly double[] Widths = new double[ExcelColumns];
        internal readonly List<CellHint> Hints = new List<CellHint>();
        internal bool Limited;
        internal readonly SortedDictionary<int, string[]> Cells = new SortedDictionary<int, string[]>();
        private int[,] merges;
        internal List<MergeHint> MergeHints;

        internal void Merge(string reference, ref int budget)
        {
            int left, top, right, bottom;
            int split = reference.IndexOf(':');
            CellAddress(split < 0 ? reference : reference.Substring(0, split), out left, out top);
            CellAddress(split < 0 ? reference : reference.Substring(split + 1), out right, out bottom);
            if (right < left || bottom < top) throw new InvalidDataException("Invalid worksheet merge.");
            Rows = Math.Max(Rows, bottom);
            Columns = Math.Max(Columns, right);
            top -= RowOffset;
            bottom -= RowOffset;
            // Two rectangles exclude the anchor. A clipped difference grid avoids
            // expanding giant merged ranges or walking each cell per XML node.
            Cover(top, left + 1, top, right);
            Cover(top + 1, left, bottom, right);
            top = Math.Max(top, 1);
            bottom = Math.Min(bottom, VisibleRows);
            right = Math.Min(right, ExcelColumns);
            if (top > bottom || left > right || top == bottom && left == right) return;
            if (budget <= 0 || MergeHints != null && MergeHints.Count >= 256)
            {
                Limited = true;
                return;
            }
            if (MergeHints == null) MergeHints = new List<MergeHint>();
            foreach (var span in MergeHints)
                if (span.row <= bottom && span.endRow >= top && span.column <= right && span.endColumn >= left)
                    return; // Overlapping ranges cannot both be drawn.
            --budget;
            MergeHints.Add(new MergeHint { row = top, column = left, endRow = bottom, endColumn = right });
        }

        private void Cover(int top, int left, int bottom, int right)
        {
            top = Math.Max(top, 1);
            bottom = Math.Min(bottom, VisibleRows);
            right = Math.Min(right, ExcelColumns);
            if (top > bottom || left > right) return;
            if (merges == null) merges = new int[RowLimit + 2, ExcelColumns + 2];
            ++merges[top, left];
            --merges[top, right + 1];
            --merges[bottom + 1, left];
            ++merges[bottom + 1, right + 1];
        }

        internal void ClearMergedCells()
        {
            if (merges == null) return;
            for (int row = 1; row <= Math.Min(Rows - RowOffset, VisibleRows); row++)
            {
                string[] values;
                Cells.TryGetValue(row, out values);
                for (int col = 1; col <= Math.Min(Columns, ExcelColumns); col++)
                {
                    merges[row, col] += merges[row - 1, col] + merges[row, col - 1] - merges[row - 1, col - 1];
                    if (values != null && merges[row, col] > 0) values[col - 1] = null;
                }
            }
            merges = null;
        }
    }

    private sealed class MergeHint
    {
        public int row, column, endRow, endColumn;
    }

    private sealed class CellHint
    {
        public int row, column;
        public string type, align;
        public bool header, bold;
    }

    private sealed class CellStyle
    {
        internal int Font, Format;
        internal string Align;
    }

    private void ExcelStyles(string path, List<bool> fonts, List<CellStyle> styles)
    {
        if (path == null || !path.StartsWith("xl/", StringComparison.Ordinal) ||
            !path.EndsWith(".xml", StringComparison.OrdinalIgnoreCase) || !parts.ContainsKey(path)) return;
        Xml(path, "styleSheet", S, xml => Children(xml, block => {
            if (Is(block, "fonts", S))
                Children(block, font => {
                    if (!Is(font, "font", S) || fonts.Count >= 4096) return;
                    bool bold = false;
                    Children(font, flag => {
                        if (Is(flag, "b", S)) bold = flag.GetAttribute("val") != "0" && flag.GetAttribute("val") != "false";
                    });
                    fonts.Add(bold);
                });
            if (Is(block, "cellXfs", S))
                Children(block, style => {
                    if (!Is(style, "xf", S) || styles.Count >= 4096) return;
                    var item = new CellStyle();
                    Int32.TryParse(style.GetAttribute("fontId"), NumberStyles.None, CultureInfo.InvariantCulture, out item.Font);
                    Int32.TryParse(style.GetAttribute("numFmtId"), NumberStyles.None, CultureInfo.InvariantCulture, out item.Format);
                    bool apply = style.GetAttribute("applyAlignment") != "0" && style.GetAttribute("applyAlignment") != "false";
                    Children(style, alignment => {
                        if (!apply || !Is(alignment, "alignment", S)) return;
                        string value = alignment.GetAttribute("horizontal");
                        if (value == "left" || value == "center" || value == "right") item.Align = value;
                        else if (value == "centerContinuous") item.Align = "center";
                    });
                    styles.Add(item);
                });
        }));
    }

    private static CellHint ExcelHint(int row, int col, XElement cell, string type, List<bool> fonts, List<CellStyle> styles)
    {
        int index;
        Int32.TryParse((string)cell.Attribute("s"), NumberStyles.None, CultureInfo.InvariantCulture, out index);
        var style = index < styles.Count ? styles[index] : null;
        int format = style == null ? 0 : style.Format;
        string kind = type == "b" ? "boolean" : type == "e" ? "error" : type == "d" ? "date" :
            type == "s" || type == "str" || type == "inlineStr" ? "text" :
            format >= 14 && format <= 22 || format >= 45 && format <= 47 ? "date" : "number";
        bool bold = style != null && style.Font < fonts.Count && fonts[style.Font];
        string align = style != null && style.Align != null ? style.Align : kind == "number" || kind == "date" ? "right" :
            kind == "boolean" || kind == "error" ? "center" : "left";
        return new CellHint { row = row, column = col, type = kind, align = align,
            bold = bold, header = row == 1 && (kind == "text" || bold) };
    }

    private void Excel()
    {
        const string part = "xl/workbook.xml";
        var sheets = new List<KeyValuePair<string, string>>();
        int count = 0;
        bool found = false;
        Xml(part, "workbook", S, xml => Children(xml, list => {
            if (!Is(list, "sheets", S)) return;
            if (found) throw new InvalidDataException();
            found = true;
            Children(list, sheet => {
                if (!Is(sheet, "sheet", S)) return;
                if (++count > SheetLimit) { output.Truncated = true; return; }
                string name = sheet.GetAttribute("name");
                if (String.IsNullOrWhiteSpace(name)) throw new InvalidDataException();
                sheets.Add(new KeyValuePair<string, string>(name, Id(sheet)));
            });
        }));
        if (!found) throw new InvalidDataException("Missing sheet list.");
        if (count == 0) { output.Add(Local("No worksheets.", "没有工作表。")); return; }
        var relationships = Relationships(part);
        string stylePart = relationships.Values.Where(r => r.Type == "styles").Select(r => r.Target).FirstOrDefault() ?? "xl/styles.xml";
        var fonts = new List<bool>();
        var styles = new List<CellStyle>();
        try { ExcelStyles(stylePart, fonts, styles); }
        catch (XmlLimit) { if (window != null) throw; output.Truncated = true; }
        catch (InvalidDataException) { if (window != null) throw; fonts.Clear(); styles.Clear(); }
        catch (System.Xml.XmlException) { if (window != null) throw; fonts.Clear(); styles.Clear(); }
        string sharedPart = relationships.Values.Where(r => r.Type == "sharedStrings").Select(r => r.Target).FirstOrDefault();
        if (sharedPart == null && parts.ContainsKey("xl/sharedStrings.xml")) sharedPart = "xl/sharedStrings.xml";
        if (sharedPart != null && (!sharedPart.StartsWith("xl/", StringComparison.Ordinal) ||
            !sharedPart.EndsWith(".xml", StringComparison.OrdinalIgnoreCase))) throw new InvalidDataException();
        var shared = new List<string>();
        bool sharedLimited = false, loadedShared = false;
        output.Add(Local(count + " sheets", count + " 张工作表") + "\n\n");
        int mergeBudget = 512;
        for (int s = 0; s < sheets.Count; s++)
        {
            if (output.Full && window == null) break;
            var entry = sheets[s];
            var sheet = new Sheet { Name = entry.Key, Id = entry.Value };
            var target = Target(relationships, sheet.Id, "xl/");
            if (window != null)
            {
                if (!parts.ContainsKey(target.Target)) throw new InvalidDataException("Missing sheet.");
                if (window.First) window.Names.Add(PlainHint(sheet.Name, 120));
                if (s != (window.Index - 1) / SheetWindows) continue;
                sheet.VisibleRows = SheetWindowRows;
                sheet.RowOffset = ((window.Index - 1) % SheetWindows) * SheetWindowRows;
            }
            if (target.Type != "worksheet")
            {
                if (sheet.RowOffset != 0) throw new InvalidDataException("No worksheet window.");
                output.Truncated = true;
                output.Add("## " + output.Text(sheet.Name, 120) + "\n\n" +
                    Local("This sheet does not contain a cell grid.", "此工作表没有可预览的单元格网格。") + "\n\n");
                sheetHints.Add(new { name = PlainHint(sheet.Name, 120), columns = new object[0], cells = new object[0] });
                continue;
            }
            try
            {
                // On a tiny part, keep the trailing mergeCells metadata, even for a sparse
                // row outside the viewport. Never drain a large worksheet for it.
                bool smallPart = parts.ContainsKey(target.Target) && parts[target.Target].Entry.Length <= 65536;
                Xml(target.Target, "worksheet", S, xml => Children(xml, item => {
                    if (Is(item, "dimension", S))
                    {
                        var dimension = item.GetAttribute("ref");
                        if (!String.IsNullOrEmpty(dimension))
                        {
                            int x, y, colon = dimension.LastIndexOf(':');
                            CellAddress(dimension.Substring(colon + 1), out x, out y);
                            // Producers commonly emit A1 even for an empty sheet.
                            if (x != 1 || y != 1) { sheet.Rows = Math.Max(sheet.Rows, y); sheet.Columns = Math.Max(sheet.Columns, x); }
                        }
                    }
                    else if (Is(item, "cols", S)) Children(item, col => {
                        if (!Is(col, "col", S)) return;
                        int from, to;
                        double width;
                        if (Int32.TryParse(col.GetAttribute("min"), out from) && Int32.TryParse(col.GetAttribute("max"), out to) &&
                            Double.TryParse(col.GetAttribute("width"), NumberStyles.AllowDecimalPoint, CultureInfo.InvariantCulture, out width) &&
                            from > 0 && to >= from && width > 0 && !Double.IsInfinity(width))
                            for (int i = from; i <= Math.Min(to, ExcelColumns); ++i)
                                sheet.Widths[i - 1] = Math.Max(6, Math.Min(48, width));
                    });
                    else if (Is(item, "sheetData", S))
                    {
                        int row = 0, visitedCells = 0, visibleText = 0;
                        Children(item, r => {
                            if (!Is(r, "row", S)) return;
                            string index = r.GetAttribute("r");
                            row = index == null ? row + 1 : Positive(index, 1048576);
                            if (row > 1048576) throw new InvalidDataException();
                            if (window == null && row > RowLimit) { sheet.Rows = Math.Max(sheet.Rows, row); if (smallPart) return; throw new XmlLimit(); }
                            bool canInferRow = index == null;
                            int col = 0;
                            Children(r, c => {
                                if (!Is(c, "c", S)) return;
                                string address = c.GetAttribute("r");
                                if (address == null) ++col;
                                else
                                {
                                    int cellRow;
                                    CellAddress(address, out col, out cellRow);
                                    if (canInferRow) row = cellRow;
                                    if (cellRow != row) throw new InvalidDataException("Cell is outside its row.");
                                }
                                canInferRow = false;
                                if (col > 16384) throw new InvalidDataException();
                                sheet.Rows = Math.Max(sheet.Rows, row);
                                sheet.Columns = Math.Max(sheet.Columns, col);
                                int localRow = row - sheet.RowOffset;
                                if (window != null && (localRow < 1 || localRow > sheet.VisibleRows)) return;
                                if (localRow > RowLimit || ++visitedCells > RowLimit * ExcelColumns) throw new XmlLimit();
                                if (col > ExcelColumns) return;
                                var cell = Element(c);
                                string t = (string)cell.Attribute("t"), value = (string)cell.Element(S + "v");
                                if (t == "s" && value != null)
                                {
                                    if (!loadedShared)
                                    {
                                        loadedShared = true;
                                        if (sharedPart == null) throw new InvalidDataException("Missing shared strings.");
                                        try
                                        {
                                            Xml(sharedPart, "sst", S, strings => Children(strings, si => {
                                                if (!Is(si, "si", S)) return;
                                                if (shared.Count >= 50000) throw new XmlLimit();
                                                string text = RichText(Element(si));
                                                int cap = Math.Min(text.Length, ExcelCellText + 1);
                                                if (cap < text.Length && Char.IsHighSurrogate(text[cap - 1])) --cap;
                                                shared.Add(text.Substring(0, cap));
                                            }));
                                        }
                                        catch (XmlLimit) { if (window != null) throw; sharedLimited = true; }
                                    }
                                    int i;
                                    if (!Int32.TryParse(value, NumberStyles.None, CultureInfo.InvariantCulture, out i) ||
                                        i >= shared.Count && !sharedLimited) throw new InvalidDataException("Invalid shared string index.");
                                    if (i < shared.Count) value = shared[i];
                                    else { value = "…"; sheet.Limited = true; }
                                }
                                else if (t == "inlineStr") value = RichText(cell.Element(S + "is"));
                                else if (t == "b") value = value == "1" ? "TRUE" : value == "0" ? "FALSE" : value;
                                if (String.IsNullOrEmpty(value)) return;
                                string[] rowCells;
                                if (!sheet.Cells.TryGetValue(localRow, out rowCells)) sheet.Cells.Add(localRow, rowCells = new string[ExcelColumns]);
                                rowCells[col - 1] = value;
                                visibleText += Math.Min(ExcelCellText, (value ?? "").Length);
                                if (visibleText > PreviewEdit.TextLimit) throw new XmlLimit();
                                if (cellHintBudget > 0)
                                {
                                    --cellHintBudget;
                                    var hint = ExcelHint(row, col, cell, t, fonts, styles);
                                    hint.row = localRow;
                                    sheet.Hints.Add(hint);
                                }
                            });
                            sheet.Rows = Math.Max(sheet.Rows, row);
                        });
                    }
                    else if (Is(item, "mergeCells", S))
                        Children(item, merge => {
                            if (Is(merge, "mergeCell", S)) sheet.Merge(merge.GetAttribute("ref") ?? "", ref mergeBudget);
                        });
                }));
            }
            catch (XmlLimit) { if (window != null) throw; sheet.Limited = true; }
            if (window != null)
            {
                if (sheet.RowOffset != 0 && sheet.Rows <= sheet.RowOffset)
                    throw new InvalidDataException("Worksheet window is outside the grid.");
                window.More = sheet.Rows > sheet.RowOffset + sheet.VisibleRows &&
                    sheet.RowOffset + sheet.VisibleRows < SheetWindowRows * SheetWindows;
            }
            WriteSheet(sheet);
        }
    }

    private static string RichText(XElement value)
    {
        if (value == null) return "";
        return String.Concat(value.Elements().Where(x => x.Name == S + "t" || x.Name == S + "r")
            .Select(x => x.Name == S + "t" ? x.Value : (string)x.Element(S + "t")));
    }

    private void WriteSheet(Sheet sheet)
    {
        var formatted = new List<string[]>();
        bool alreadyTruncated = output.Truncated;
        output.Truncated = false;
        string name = output.Text(sheet.Name, 120);
        int width = Math.Min(ExcelColumns, sheet.Columns);
        sheet.ClearMergedCells();
        var columns = new List<object>();
        for (int col = 0; col < width; ++col)
        {
            int max = 6;
            if (sheet.Widths[col] == 0)
                foreach (var values in sheet.Cells.Values)
                {
                    var cell = values[col];
                    if (cell == null) continue;
                    int count = 2;
                    foreach (char c in cell)
                    {
                        if (c == '\n' || c == '\r' || count >= 48) break;
                        count += c >= '\u2e80' && !Char.IsLowSurrogate(c) ? 2 : Char.IsLowSurrogate(c) ? 0 : 1;
                    }
                    max = Math.Max(max, Math.Min(48, count));
                }
            columns.Add(new { index = col + 1, label = ColumnLabel(col + 1),
                widthChars = sheet.Widths[col] == 0 ? max : sheet.Widths[col] });
        }
        sheetHints.Add(new { name = PlainHint(sheet.Name, 120), columns,
            cells = sheet.Hints.Where(h => sheet.Cells[h.row][h.column - 1] != null).ToArray(),
            merges = sheet.MergeHints == null ? new MergeHint[0] : sheet.MergeHints.ToArray() });
        for (int index = 1; (sheet.Cells.Count != 0 || sheet.MergeHints != null) &&
            index <= Math.Min(sheet.VisibleRows, sheet.Rows - sheet.RowOffset); index++)
        {
            var row = new string[width + 1];
            row[0] = (index + sheet.RowOffset).ToString(CultureInfo.InvariantCulture);
            string[] values;
            if (sheet.Cells.TryGetValue(index, out values))
            {
                for (int col = 0; col < width; col++) row[col + 1] = output.Text(values[col] ?? "", ExcelCellText);
                // Punctuation may be doubled by Markdown escaping. Keep the row
                // and its rightmost columns even if every cell needs escaping.
                if (row.Sum(cell => cell.Length) + 3 * row.Length + 1 > PreviewEdit.ColumnLimit)
                    for (int col = 0; col < width; col++) row[col + 1] = output.Text(values[col] ?? "", 60);
            }
            formatted.Add(row);
        }
        bool clipped = sheet.Rows > (window == null ? RowLimit : SheetWindowRows * SheetWindows) ||
            sheet.Columns > ExcelColumns || output.Truncated;
        output.Truncated = alreadyTruncated || sheet.Limited || clipped;
        string dimensions = sheet.Rows.ToString(CultureInfo.InvariantCulture) + " × " +
            sheet.Columns.ToString(CultureInfo.InvariantCulture);
        output.Add("## " + name + "\n\n" +
            Local(dimensions + " rows × columns", dimensions + " 行 × 列") +
            (sheet.Limited ? Local(" · Partial sheet data", " · 工作表数据不完整") : "") +
            (clipped ? Local(" · Preview range or cell text clipped", " · 预览范围或单元格文本已截断") : "") + "\n\n");
        if (formatted.Count == 0)
            output.Add(Local("No cell values in the preview range.", "预览范围内没有单元格值。") + "\n\n");
        else
            output.Table(new[] { Local("Row", "行") }.Concat(Enumerable.Range(1, width).Select(ColumnLabel)).ToArray(), formatted);
    }

    private static int Positive(string text, int max)
    {
        int number;
        if (!Int32.TryParse(text, NumberStyles.None, CultureInfo.InvariantCulture, out number) || number < 1 || number > max)
            throw new InvalidDataException("Invalid worksheet coordinate.");
        return number;
    }

    private static void CellAddress(string address, out int column, out int row)
    {
        int i = 0;
        column = 0;
        while (i < address.Length && address[i] >= 'A' && address[i] <= 'Z' && i < 3)
            column = column * 26 + address[i++] - 'A' + 1;
        if (column < 1 || column > 16384) throw new InvalidDataException("Invalid worksheet column.");
        row = Positive(address.Substring(i), 1048576);
    }

    private static string ColumnLabel(int column)
    {
        string name = "";
        for (; column > 0; column /= 26) { --column; name = (char)('A' + column % 26) + name; }
        return name;
    }

    private void PowerPoint()
    {
        const string part = "ppt/presentation.xml";
        var ids = new List<string>();
        int count = 0;
        Xml(part, "presentation", P, xml => Children(xml, list => {
            if (Is(list, "sldSz", P)) {
                int w, h;
                if (Int32.TryParse(list.GetAttribute("cx"), out w) && Int32.TryParse(list.GetAttribute("cy"), out h) &&
                    w >= 914400 && h >= 914400 && w <= 51206400 && h <= 51206400) { slideCx = w; slideCy = h; }
            }
            if (!Is(list, "sldIdLst", P)) return;
            Children(list, slide => {
                if (!Is(slide, "sldId", P)) return;
                if (++count <= SlideLimit) ids.Add(Id(slide));
                else output.Truncated = true;
            });
        }));
        if (count == 0) { output.Add(Local("No slides.", "没有幻灯片。")); return; }
        var relationships = Relationships(part);
        for (int i = 0; i < ids.Count; i++)
        {
            var target = Target(relationships, ids[i], "ppt/");
            if (target.Type != "slide") throw new InvalidDataException("Invalid slide relationship.");
            if (window != null && i + 1 != window.Index)
            {
                if (!parts.ContainsKey(target.Target)) throw new InvalidDataException("Missing slide.");
                if (window.First)
                {
                    string label = null;
                    // Outline strings are optional: never inflate the unselected
                    // page into a scene tree, traverse its images, or rasterize it.
                    long length = parts[target.Target].Entry.Length;
                    if (length <= 256 * 1024 && length <= remaining && clock.ElapsedMilliseconds < 1000)
                        label = SlideOutline(target.Target);
                    window.Names.Add(label ?? SlideLabel(i + 1));
                }
                continue;
            }
            var title = new List<string>();
            var content = new List<string>();
            string titleHint = null, snippetHint = null;
            bool limited = false;
            XElement tree = null, background = null;
            try
            {
                readingOutline = true;
                Xml(target.Target, "sld", P, xml => Children(xml, common => {
                    if (!Is(common, "cSld", P)) return;
                    Children(common, shapes => {
                        if (Is(shapes, "bg", P)) background = Element(shapes);
                        if (!Is(shapes, "spTree", P)) return;
                        tree = Element(shapes);
                        foreach (var shape in tree.Descendants().Where(x => x.Name == P + "sp" || x.Name == A + "tc"))
                        {
                            var body = shape.Element(shape.Name == P + "sp" ? P + "txBody" : A + "txBody");
                            if (body == null) continue;
                            var nv = shape.Element(P + "nvSpPr");
                            var placeholder = nv == null ? null : nv.Descendants(P + "ph").FirstOrDefault();
                            string role = placeholder == null ? null : (string)placeholder.Attribute("type");
                            var destination = role == "title" || role == "ctrTitle" ? title : content;
                            foreach (var paragraph in body.Elements(A + "p"))
                            {
                                string raw = String.Concat(paragraph.Descendants(A + "t").Select(x => x.Value));
                                if (!output.Full)
                                {
                                    string text = output.Text(raw);
                                    if (text.Length != 0) destination.Add(text);
                                }
                                if (destination == title && titleHint == null)
                                {
                                    string text = PlainHint(raw, 160);
                                    if (text.Length != 0) titleHint = text;
                                }
                                if (destination == content && snippetHint == null)
                                {
                                    string text = PlainHint(raw, 240);
                                    if (text.Length != 0) snippetHint = text;
                                }
                            }
                        }
                    });
                }));
            }
            catch (XmlLimit) { if (window != null) throw; limited = output.Truncated = true; }
            catch (TimeoutException) { if (!output.Full || !current()) throw; break; }
            finally { readingOutline = false; }
            var hint = new Dictionary<string, object> { {"index", i + 1}, {"title", titleHint ?? snippetHint ?? ""}, {"snippet", snippetHint ?? titleHint ?? ""} };
            if (window != null)
            {
                window.More = i + 1 < ids.Count;
                if (window.First) window.Names.Add(titleHint ?? PlainHint(snippetHint ?? SlideLabel(i + 1), 160));
            }
            if (tree != null) RenderSlide(target.Target, tree, background, hint);
            slideHints.Add(hint);
            if (output.Full) continue;
            var page = (i + 1).ToString(CultureInfo.InvariantCulture) + "/" + count.ToString(CultureInfo.InvariantCulture);
            output.Add("## " + Local("Slide " + page, "第 " + page + " 页") +
                (title.Count == 0 ? "" : " · " + title[0]) + "\n\n");
            if (limited) output.Add(Local("Slide text exceeded the preview limit.", "此页文本超出预览上限。") + "\n\n");
            if (title.Count == 0 && content.Count == 0 && !limited)
                output.Add(Local("No slide text.", "此页没有文本。") + "\n\n");
            foreach (string line in title.Skip(1).Concat(content))
            {
                output.Add("- " + line + "\n");
                if (output.Full) break;
            }
            output.Add("\n");
        }
    }

    private string SlideLabel(int page) { return Local("Slide " + page, "第 " + page + " 页"); }

    private string SlideOutline(string path)
    {
        string first = null, title = null;
        Xml(path, "sld", P, r => {
            bool inTitle = false;
            while (Next(r))
            {
                if (r.NodeType != XmlNodeType.Element) continue;
                if (Is(r, "sp", P)) inTitle = false;
                if (Is(r, "ph", P)) inTitle = r.GetAttribute("type") == "title" || r.GetAttribute("type") == "ctrTitle";
                if (Is(r, "t", A) && (first == null || inTitle && title == null))
                {
                    string label = PlainHint(Element(r).Value, 160);
                    if (label.Length == 0) continue;
                    if (first == null) first = label;
                    if (inTitle) title = label;
                }
            }
        });
        return title ?? first;
    }
}
