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

    private void Word()
    {
        bool body = false, list = false;
        Xml("word/document.xml", "document", W, xml => Children(xml, part => {
            if (!Is(part, "body", W)) return;
            if (body) throw new InvalidDataException("Multiple Word bodies.");
            body = true;
            Children(part, block => {
                if (Is(block, "p", W))
                {
                    XElement para = Element(block), properties = para.Element(W + "pPr");
                    string text = output.Text(WordText(para));
                    if (text.Length == 0) return;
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
                }
                else if (Is(block, "tbl", W))
                {
                    if (list) output.Add("\n");
                    list = false;
                    WordTable(block);
                }
            });
        }));
        if (!body) throw new InvalidDataException("Missing Word body.");
    }

    private void WordTable(XmlReader table)
    {
        var rows = new List<string[]>();
        int width = 0;
        Children(table, row => {
            if (!Is(row, "tr", W)) return;
            if (rows.Count >= 240) { output.Truncated = true; return; }
            var values = new List<string>();
            Children(row, cell => {
                if (!Is(cell, "tc", W)) return;
                if (values.Count >= ColumnLimit) { output.Truncated = true; return; }
                values.Add(output.Text(String.Join(" ", Element(cell).Descendants(W + "p").Select(WordText)), 120));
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
        internal bool Limited;
        internal readonly SortedDictionary<int, string[]> Cells = new SortedDictionary<int, string[]>();
        private readonly int[,] merges = new int[RowLimit + 2, ExcelColumns + 2];

        internal void Merge(string reference)
        {
            int left, top, right, bottom;
            int split = reference.IndexOf(':');
            CellAddress(split < 0 ? reference : reference.Substring(0, split), out left, out top);
            CellAddress(split < 0 ? reference : reference.Substring(split + 1), out right, out bottom);
            if (right < left || bottom < top) throw new InvalidDataException("Invalid worksheet merge.");
            Rows = Math.Max(Rows, bottom);
            Columns = Math.Max(Columns, right);
            // Two rectangles exclude the anchor. A clipped difference grid avoids
            // expanding giant merged ranges or walking each cell per XML node.
            Cover(top, left + 1, top, right);
            Cover(top + 1, left, bottom, right);
        }

        private void Cover(int top, int left, int bottom, int right)
        {
            bottom = Math.Min(bottom, RowLimit);
            right = Math.Min(right, ExcelColumns);
            if (top > bottom || left > right) return;
            ++merges[top, left];
            --merges[top, right + 1];
            --merges[bottom + 1, left];
            ++merges[bottom + 1, right + 1];
        }

        internal void ClearMergedCells()
        {
            for (int row = 1; row <= Math.Min(Rows, RowLimit); row++)
            {
                string[] values;
                Cells.TryGetValue(row, out values);
                for (int col = 1; col <= Math.Min(Columns, ExcelColumns); col++)
                {
                    merges[row, col] += merges[row - 1, col] + merges[row, col - 1] - merges[row - 1, col - 1];
                    if (values != null && merges[row, col] > 0) values[col - 1] = null;
                }
            }
        }
    }

    private void Excel()
    {
        const string part = "xl/workbook.xml";
        var sheets = new List<Sheet>();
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
                sheets.Add(new Sheet { Name = name, Id = Id(sheet) });
            });
        }));
        if (!found) throw new InvalidDataException("Missing sheet list.");
        if (count == 0) { output.Add(Local("No worksheets.", "没有工作表。")); return; }
        var relationships = Relationships(part);
        string sharedPart = relationships.Values.Where(r => r.Type == "sharedStrings").Select(r => r.Target).FirstOrDefault();
        if (sharedPart == null && parts.ContainsKey("xl/sharedStrings.xml")) sharedPart = "xl/sharedStrings.xml";
        if (sharedPart != null && (!sharedPart.StartsWith("xl/", StringComparison.Ordinal) ||
            !sharedPart.EndsWith(".xml", StringComparison.OrdinalIgnoreCase))) throw new InvalidDataException();
        var shared = new List<string>();
        bool sharedLimited = false, loadedShared = false;
        output.Add(Local(count + " sheets", count + " 张工作表") + "\n\n");
        foreach (var sheet in sheets)
        {
            if (output.Full) break;
            var target = Target(relationships, sheet.Id, "xl/");
            if (target.Type != "worksheet")
            {
                output.Truncated = true;
                output.Add("## " + output.Text(sheet.Name, 120) + "\n\n" +
                    Local("This sheet does not contain a cell grid.", "此工作表没有可预览的单元格网格。") + "\n\n");
                continue;
            }
            try
            {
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
                    else if (Is(item, "sheetData", S))
                    {
                        int row = 0;
                        Children(item, r => {
                            if (!Is(r, "row", S)) return;
                            string index = r.GetAttribute("r");
                            row = index == null ? row + 1 : Positive(index, 1048576);
                            if (row > 1048576) throw new InvalidDataException();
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
                                if (row > RowLimit || col > ExcelColumns) return;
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
                                        catch (XmlLimit) { sharedLimited = true; }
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
                                if (!sheet.Cells.TryGetValue(row, out rowCells)) sheet.Cells.Add(row, rowCells = new string[ExcelColumns]);
                                rowCells[col - 1] = value;
                            });
                            sheet.Rows = Math.Max(sheet.Rows, row);
                        });
                    }
                    else if (Is(item, "mergeCells", S))
                        Children(item, merge => {
                            if (Is(merge, "mergeCell", S)) sheet.Merge(merge.GetAttribute("ref") ?? "");
                        });
                }));
            }
            catch (XmlLimit) { sheet.Limited = true; }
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
        for (int index = 1; sheet.Cells.Count != 0 && index <= Math.Min(RowLimit, sheet.Rows); index++)
        {
            var row = new string[width + 1];
            row[0] = index.ToString(CultureInfo.InvariantCulture);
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
        bool clipped = sheet.Rows > RowLimit || sheet.Columns > ExcelColumns || output.Truncated;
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
            if (!Is(list, "sldIdLst", P)) return;
            Children(list, slide => {
                if (!Is(slide, "sldId", P)) return;
                if (++count <= SlideLimit) ids.Add(Id(slide));
                else output.Truncated = true;
            });
        }));
        if (count == 0) { output.Add(Local("No slides.", "没有幻灯片。")); return; }
        var relationships = Relationships(part);
        for (int i = 0; i < ids.Count && !output.Full; i++)
        {
            var target = Target(relationships, ids[i], "ppt/");
            if (target.Type != "slide") throw new InvalidDataException("Invalid slide relationship.");
            var title = new List<string>();
            var content = new List<string>();
            bool limited = false;
            try
            {
                Xml(target.Target, "sld", P, xml => Children(xml, common => {
                    if (!Is(common, "cSld", P)) return;
                    Children(common, shapes => {
                        if (!Is(shapes, "spTree", P)) return;
                        foreach (var shape in Element(shapes).Descendants().Where(x => x.Name == P + "sp" || x.Name == A + "tc"))
                        {
                            var body = shape.Element(shape.Name == P + "sp" ? P + "txBody" : A + "txBody");
                            if (body == null) continue;
                            var nv = shape.Element(P + "nvSpPr");
                            var placeholder = nv == null ? null : nv.Descendants(P + "ph").FirstOrDefault();
                            string role = placeholder == null ? null : (string)placeholder.Attribute("type");
                            var destination = role == "title" || role == "ctrTitle" ? title : content;
                            foreach (var paragraph in body.Elements(A + "p"))
                            {
                                string text = output.Text(String.Concat(paragraph.Descendants(A + "t").Select(x => x.Value)));
                                if (text.Length != 0) destination.Add(text);
                            }
                        }
                    });
                }));
            }
            catch (XmlLimit) { limited = output.Truncated = true; }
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
}
