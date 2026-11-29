using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Globalization;
using System.Linq;
using System.Text.RegularExpressions;
using System.Xml.Linq;

internal sealed partial class PreviewOffice
{
    private sealed class GlyphSpan { internal string Text; internal Font Font; internal Color Ink; internal float Width; }
    private void PaintText(Graphics g,XElement body,RectangleF box,SlidePalette colors,int defaultSize,XElement masterStyle=null)
    {
        if (body == null) return;
        var bp = Child(body,A+"bodyPr");
        float x = box.X + Num(bp,"lIns",91440)*unit, y = box.Y + Num(bp,"tIns",45720)*unit;
        float width = box.Right - Num(bp,"rIns",91440)*unit - x;
        if (width < 1) return;
        var state = g.Save();
        try {
            g.SetClip(box,CombineMode.Intersect);
            using (var format = (StringFormat)StringFormat.GenericTypographic.Clone()) {
                format.FormatFlags |= StringFormatFlags.MeasureTrailingSpaces;
                foreach (var paragraph in body.Elements(A+"p").Take(256)) {
                    RenderCheck();
                    var pp = Child(paragraph,A+"pPr");
                    string level = "lvl"+(1+(int)Math.Max(0,Math.Min(8,Num(pp,"lvl",0)))).ToString(CultureInfo.InvariantCulture)+"pPr";
                    var inherited = Child(Child(body,A+"lstStyle"),A+level) ?? Child(masterStyle,A+level);
                    var defaults = Child(pp,A+"defRPr") ?? Child(inherited,A+"defRPr");
                    var runs = paragraph.Elements().Where(r=>r.Name==A+"r" || r.Name==A+"fld" || r.Name==A+"br").Take(512);
                    var fonts = new List<Font>();
                    try {
                        var line = new List<GlyphSpan>();
                        float used=0, height=0;
                        string alignment=Attr(pp,"algn") ?? Attr(inherited,"algn");
                        Action flush = () => {
                            float dx=x + (alignment=="ctr" ? (width-used)/2 : alignment=="r" ? width-used : 0);
                            foreach(var span in line) {
                                using (var brush=new SolidBrush(span.Ink)) g.DrawString(span.Text,span.Font,brush,dx,y,format);
                                dx+=span.Width;
                            }
                            y+=Math.Max(height,5); line.Clear(); used=height=0;
                        };
                        bool bullet=Child(pp,A+"buNone")==null && (Child(pp,A+"buChar")!=null || Child(pp,A+"buAutoNum")!=null || Child(inherited,A+"buChar")!=null);
                        foreach(var r in runs) {
                            RenderCheck();
                            if(y>=box.Bottom) return;
                            if(r.Name==A+"br") { flush(); continue; }
                            var props=Child(r,A+"rPr");
                            float px=Math.Max(4,Math.Min(180,Num(props,"sz",Num(defaults,"sz",defaultSize))*127*unit));
                            var font=new Font("Microsoft YaHei UI",px,
                                ((Attr(props,"b") ?? Attr(defaults,"b"))=="1" ? FontStyle.Bold : FontStyle.Regular) |
                                ((Attr(props,"i") ?? Attr(defaults,"i"))=="1" ? FontStyle.Italic : FontStyle.Regular),GraphicsUnit.Pixel);
                            fonts.Add(font);
                            Color ink=colors.Read(Child(props,A+"solidFill"),colors.Read(Child(defaults,A+"solidFill"),Color.Black));
                            string text=(bullet ? "• " : "")+PlainHintRaw((string)Child(r,A+"t") ?? "");
                            bullet=false;
                            foreach(Match token in Regex.Matches(text,@"[A-Za-z0-9\p{M}]{1,48}|\s+|[\uD800-\uDBFF][\uDC00-\uDFFF]|.")) {
                                float w=g.MeasureString(token.Value,font,Int32.MaxValue,format).Width;
                                if(used>0 && used+w>width) flush();
                                if(y>=box.Bottom) return;
                                line.Add(new GlyphSpan{Text=token.Value,Font=font,Ink=ink,Width=w});
                                used+=w; height=Math.Max(height,font.GetHeight(g));
                            }
                        }
                        flush();
                    } finally { foreach(var font in fonts) font.Dispose(); }
                    if(y>=box.Bottom) return;
                }
            }
        } finally { g.Restore(state); }
    }
    private static string PlainHintRaw(string raw)
    {
        int length=Math.Min(raw.Length,4096);
        if(length<raw.Length && Char.IsHighSurrogate(raw[length-1])) length--;
        return raw.Substring(0,length);
    }
}
