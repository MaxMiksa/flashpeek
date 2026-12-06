using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Drawing2D;
using System.Drawing.Imaging;
using System.Globalization;
using System.IO;
using System.Linq;
using System.Text.RegularExpressions;
using System.Xml.Linq;

// Only the pixels we paint reach the UI. No document markup, URI or font is handed to the view.
internal sealed partial class PreviewOffice
{
    private Func<byte[], string> stageFrame;
    private Func<byte[], int, int, object> firstFrame;
    private int slideCx = 9144000, slideCy = 6858000, frameBudget = 24 << 20, renderXmlBudget = 12 << 20;
    private readonly Stopwatch renderTime = new Stopwatch();
    private readonly Dictionary<string, XElement> templates = new Dictionary<string, XElement>();
    private readonly Dictionary<string, Dictionary<string, Relationship>> slideLinks = new Dictionary<string, Dictionary<string, Relationship>>();
    private readonly Dictionary<string, byte[]> pictures = new Dictionary<string, byte[]>();
    private float unit;

    private void RenderCheck()
    {
        if (!current() || renderTime.ElapsedMilliseconds >= 4200) throw new TimeoutException();
    }
    private static XElement Child(XElement x, XName name) { return x == null ? null : x.Element(name); }
    private static string Attr(XElement x, XName key) { return x == null ? null : (string)x.Attribute(key); }
    private static float Num(XElement x, string key, float fallback)
    {
        int n;
        return Int32.TryParse(Attr(x,key), NumberStyles.Integer, CultureInfo.InvariantCulture,out n) ? n : fallback;
    }
    private Dictionary<string, Relationship> SlideLinks(string part)
    {
        Dictionary<string, Relationship> links;
        if (!slideLinks.TryGetValue(part,out links)) {
            int i = part.LastIndexOf('/') + 1;
            links = parts.ContainsKey(part.Insert(i,"_rels/") + ".rels") ? Relationships(part) : new Dictionary<string, Relationship>();
            slideLinks.Add(part,links);
        }
        return links;
    }
    private string Related(string part, string type)
    {
        var link = part == null ? null : SlideLinks(part).Values.FirstOrDefault(r => r.Type == type && r.Target != null && r.Target.StartsWith("ppt/",StringComparison.Ordinal));
        return link == null ? null : link.Target;
    }
    private XElement Template(string part, string root, XNamespace ns)
    {
        XElement value = null;
        if (part != null && parts.ContainsKey(part) && !templates.TryGetValue(part,out value)) {
            Xml(part,root,ns,r => value = Element(r));
            templates.Add(part,value);
        }
        return value;
    }

    private sealed class SlidePalette
    {
        private readonly Dictionary<string,Color> colors = new Dictionary<string,Color>();
        private readonly XElement mapping;
        internal SlidePalette(XElement theme, XElement map)
        {
            mapping = map;
            var scheme = theme == null ? null : theme.Descendants(A+"clrScheme").FirstOrDefault();
            if (scheme != null) foreach (var entry in scheme.Elements())
                colors[entry.Name.LocalName] = Read(entry,Color.Black);
        }
        internal Color Read(XElement fill, Color fallback)
        {
            if (fill == null) return fallback;
            foreach (var c in fill.Elements()) {
                string val = Attr(c,"val");
                if (c.Name == A+"schemeClr" && val != null) {
                    Color color;
                    if (!Regex.IsMatch(val,@"\A[A-Za-z][A-Za-z0-9]{0,15}\z")) return fallback;
                    string name = Attr(mapping,val) ?? (val == "bg1" ? "lt1" : val == "tx1" ? "dk1" : val);
                    if (colors.TryGetValue(name,out color)) return color;
                }
                if (c.Name == A+"sysClr") val = Attr(c,"lastClr");
                else if (c.Name != A+"srgbClr") continue;
                int rgb;
                if (val != null && val.Length == 6 && Int32.TryParse(val,NumberStyles.HexNumber,CultureInfo.InvariantCulture,out rgb))
                    return Color.FromArgb(unchecked((int)0xff000000) | rgb);
            }
            return fallback;
        }
    }

    private void RenderSlide(string part, XElement tree, XElement bg, Dictionary<string,object> hint)
    {
        if (stageFrame == null || frameBudget <= 0 || renderTime.ElapsedMilliseconds >= 4200) return;
        var stageFirst = (int)hint["index"] == 1 ? firstFrame : null;
        if (stageFirst != null)
        {
            var cached = stageFirst(null, 0, 0);
            if (cached != null) { hint["frame"] = cached; return; }
        }
        int outlineBudget = remaining;
        remaining = renderXmlBudget;
        clock.Stop(); renderTime.Start();
        try {
            string lp = Related(part,"slideLayout"), mp = Related(lp,"slideMaster");
            var layout = Template(lp,"sldLayout",P);
            var master = Template(mp,"sldMaster",P);
            var colors = new SlidePalette(Template(Related(mp,"theme") ?? "ppt/theme/theme1.xml","theme",A),Child(master,P+"clrMap"));
            unit = 1024f / Math.Max(slideCx,slideCy);
            int w = Math.Max(1,(int)Math.Round(slideCx*unit)), h = Math.Max(1,(int)Math.Round(slideCy*unit));
            RenderCheck();
            using (var bitmap = new Bitmap(w,h,PixelFormat.Format24bppRgb))
            using (var g = Graphics.FromImage(bitmap))
            using (var bytes = new MemoryStream()) {
                g.SmoothingMode = SmoothingMode.AntiAlias;
                g.TextRenderingHint = System.Drawing.Text.TextRenderingHint.AntiAliasGridFit;
                string bgPart = part;
                if (bg == null) { bg = Child(Child(layout,P+"cSld"),P+"bg"); bgPart = lp; }
                if (bg == null) { bg = Child(Child(master,P+"cSld"),P+"bg"); bgPart = mp; }
                var box = new RectangleF(0,0,w,h);
                g.Clear(colors.Read(Child(bg,P+"bgRef"),Color.White));
                var props = Child(bg,P+"bgPr");
                using (var brush = Fill(props,box,colors,Color.Transparent)) g.FillRectangle(brush,box);
                if (props != null) PaintImage(g,props,bgPart,box);
                foreach (var shape in tree.Elements()) {
                    RenderCheck();
                    PaintShape(g,shape,part,layout,master,colors,box);
                }
                RenderCheck();
                // The existing viewer's slide-frame contract accepts PNG only.
                bitmap.Save(bytes, ImageFormat.Png);
                if (bytes.Length > Math.Min(frameBudget,4 << 20)) return;
                RenderCheck();
                var raster = bytes.ToArray();
                hint["frame"] = stageFirst == null ?
                    new { asset = stageFrame(raster), width = w, height = h } : stageFirst(raster, w, h);
                frameBudget -= (int)bytes.Length;
            }
        }
        catch (IOException) { }
        catch (InvalidDataException) { }
        catch (ArgumentException) { }
        catch (System.Xml.XmlException) { }
        catch (System.Runtime.InteropServices.ExternalException) { }
        catch (UnauthorizedAccessException) { }
        catch (TimeoutException) { if (!current()) throw; }
        finally { renderXmlBudget = remaining; remaining = outlineBudget; renderTime.Stop(); clock.Start(); }
    }

    private static XElement Placeholder(XElement shape)
    {
        return shape == null ? null : shape.Elements().Select(n => Child(Child(n,P+"nvPr"),P+"ph")).FirstOrDefault(x => x != null);
    }
    private static XElement Inherited(XElement template, XElement ph, bool byIndex)
    {
        var tree = Child(Child(template,P+"cSld"),P+"spTree");
        if (tree == null || ph == null) return null;
        string type = Attr(ph,"type") ?? "obj";
        var shapes = tree.Elements(P+"sp").Where(s => Placeholder(s) != null);
        if (byIndex) {
            var match = shapes.FirstOrDefault(s => (Attr(Placeholder(s),"idx") ?? "0") == (Attr(ph,"idx") ?? "0"));
            if (match != null) return match;
        }
        if (!byIndex) type = type == "ctrTitle" ? "title" : type == "obj" || type == "subTitle" ? "body" : type;
        return shapes.FirstOrDefault(s => Attr(Placeholder(s),"type") == type);
    }
    private static XElement Transform(XElement shape)
    {
        return Child(Child(shape,P+"spPr"),A+"xfrm") ?? Child(shape,P+"xfrm");
    }
    private Brush Fill(XElement props, RectangleF box, SlidePalette colors, Color fallback)
    {
        var grad = Child(props,A+"gradFill");
        var stops = grad == null ? null : grad.Descendants(A+"gs").ToArray();
        if (stops != null && stops.Length >= 2 && box.Width > 0 && box.Height > 0)
            return new LinearGradientBrush(box,colors.Read(stops.First(),Color.White),colors.Read(stops.Last(),Color.White),
                Num(Child(grad,A+"lin"),"ang",0)/60000f);
        return new SolidBrush(Child(props,A+"noFill") != null ? Color.Transparent : colors.Read(Child(props,A+"solidFill"),fallback));
    }

    private void PaintShape(Graphics g, XElement shape, string part, XElement layout, XElement master, SlidePalette colors, RectangleF canvas)
    {
        if (shape.Name == P+"nvGrpSpPr" || shape.Name == P+"grpSpPr") return;
        var ph = Placeholder(shape);
        var parent = Inherited(layout,ph,true);
        var ancestor = Inherited(master,Placeholder(parent) ?? ph,false);
        string role = Attr(ph,"type") ?? Attr(Placeholder(parent),"type");
        bool title = role == "title" || role == "ctrTitle";
        var xf = Transform(shape) ?? Transform(parent) ?? Transform(ancestor);
        var off = Child(xf,A+"off"); var ext = Child(xf,A+"ext");
        var box = new RectangleF(Num(off,"x",slideCx*.05f)*unit,Num(off,"y",slideCy*(title?.05f:.25f))*unit,
            Math.Max(0,Num(ext,"cx",slideCx*.9f)*unit),Math.Max(0,Num(ext,"cy",slideCy*(title?.16f:.65f))*unit));
        var props = Child(shape,P+"spPr");
        var style = Child(shape,P+"style");
        var geom = Attr(Child(props,A+"prstGeom"),"prst");
        var line = Child(props,A+"ln");
        bool connector = geom == "line" || shape.Name == P+"cxnSp";
        using (var pen = new Pen(Child(line,A+"noFill") != null ? Color.Transparent :
            colors.Read(Child(line,A+"solidFill"),colors.Read(Child(style,A+"lnRef"),line != null || connector ? Color.Black : Color.Transparent)),
            Math.Max(.6f,Math.Min(50,Num(line,"w",12700)*unit)))) {
            if (connector) { g.DrawLine(pen,box.Left,Attr(xf,"flipV")=="1"?box.Bottom:box.Top,box.Right,Attr(xf,"flipV")=="1"?box.Top:box.Bottom); return; }
            if (!box.IntersectsWith(canvas)) return;
            using (var path = new GraphicsPath())
            using (var brush = Fill(props,box,colors,colors.Read(Child(style,A+"fillRef"),Color.Transparent))) {
                if (geom == "ellipse") path.AddEllipse(box);
                else if (geom == "roundRect") {
                    float d = Math.Min(box.Width,box.Height)*.32f;
                    path.AddArc(box.Left,box.Top,d,d,180,90); path.AddArc(box.Right-d,box.Top,d,d,270,90);
                    path.AddArc(box.Right-d,box.Bottom-d,d,d,0,90); path.AddArc(box.Left,box.Bottom-d,d,d,90,90); path.CloseFigure();
                } else path.AddRectangle(box);
                g.FillPath(brush,path); g.DrawPath(pen,path);
            }
        }
        if (shape.Name == P+"pic" && PaintImage(g,shape,part,box)) return;
        var tbl = Child(Child(Child(shape,A+"graphic"),A+"graphicData"),A+"tbl");
        if (tbl != null) { PaintTable(g,tbl,box,colors); return; }
        var body = Child(shape,P+"txBody");
        if (body != null) PaintText(g,body,box,colors,title ? 3200 : 2000,
            Child(Child(master,P+"txStyles"),P+(title ? "titleStyle" : ph != null ? "bodyStyle" : "otherStyle")));
        else if (shape.Name != P+"sp") {
            string label = PlainHint(String.Join(" ",shape.Descendants(A+"t").Take(64).Select(t=>t.Value)),300);
            if (label.Length == 0) label = Attr(shape.Descendants(P+"cNvPr").FirstOrDefault(),"name") ?? Local("Object","对象");
            g.FillRectangle(Brushes.WhiteSmoke,box); g.DrawString(label,SystemFonts.MessageBoxFont,Brushes.DimGray,box);
        }
    }
    private void PaintTable(Graphics g,XElement table,RectangleF box,SlidePalette colors)
    {
        var rows = table.Elements(A+"tr").Take(64).ToArray();
        var cols = Child(table,A+"tblGrid");
        var widths = cols == null ? new float[0] : cols.Elements(A+"gridCol").Take(32).Select(c=>Math.Max(1,Num(c,"w",1))).ToArray();
        float y = box.Y, total = rows.Sum(r=>Math.Max(1,Num(r,"h",1))), totalWidth = widths.Sum();
        foreach (var row in rows) {
            RenderCheck();
            var cells = row.Elements(A+"tc").Take(32).ToArray();
            float h = box.Height*Math.Max(1,Num(row,"h",1))/total, x = box.X;
            for (int i=0;i<cells.Length;i++) {
                float w = widths.Length == cells.Length ? box.Width*widths[i]/totalWidth : box.Width/cells.Length;
                var b = new RectangleF(x,y,w,h);
                using (var brush = Fill(Child(cells[i],A+"tcPr"),b,colors,Color.White)) g.FillRectangle(brush,b);
                g.DrawRectangle(Pens.Gray,x,y,w,h);
                PaintText(g,Child(cells[i],A+"txBody"),b,colors,1500); x += w;
            }
            y += h;
        }
    }

    private bool PaintImage(Graphics g,XElement shape,string part,RectangleF box)
    {
        var blip = shape.Descendants(A+"blip").FirstOrDefault();
        string id = Attr(blip,R+"embed");
        Relationship rel;
        if (id == null || part == null || !SlideLinks(part).TryGetValue(id,out rel) || rel.Type != "image" ||
            rel.Target == null || !rel.Target.StartsWith("ppt/media/",StringComparison.Ordinal)) return false;
        try { return PaintMediaPart(g,rel.Target,box); }
        catch (InvalidDataException) { return false; }
        catch (IOException) { return false; }
        catch (System.Xml.XmlException) { return false; }
        catch (ArgumentException) { return false; }
        catch (System.ComponentModel.Win32Exception) { return false; }
    }

    private bool PaintMediaPart(Graphics g,string target,RectangleF box)
    {
        if (target.EndsWith(".svg",StringComparison.OrdinalIgnoreCase)) {
            Part vector;
            if (!templates.ContainsKey(target) && (!parts.TryGetValue(target,out vector) ||
                templates.Count >= 128 || vector.Entry.Length > 256*1024)) return false;
            return PaintVector(g,target,box);
        }
        byte[] data;
        if (!pictures.TryGetValue(target,out data)) {
            Part source;
            string mode = MediaWorker.Mode(Path.GetExtension(target).TrimStart('.').ToLowerInvariant());
            if (stageImage == null || (mode!="jpeg" && mode!="png" && mode!="gif") || pictures.Count>=48 ||
                !parts.TryGetValue(target,out source) || source.Entry.Length > Math.Min(imageBudget,PartLimit)) return false;
            imageBudget -= (int)source.Entry.Length;
            using (var s = new XmlStream(this,source))
            using (var bytes = new MemoryStream()) {
                s.CopyTo(bytes); bytes.Position = 0;
                data = stageImage(bytes,"slide:"+mode,()=>current() && renderTime.ElapsedMilliseconds < 4200) as byte[];
            }
            pictures.Add(target,data);
        }
        if (data == null) return false;
        using (var bytes = new MemoryStream(data))
        using (var img = Image.FromStream(bytes)) g.DrawImage(img,box);
        return true;
    }
    // Inert subset: never interpret stylesheets, href, events, script, foreignObject or external fonts.
    private bool PaintVector(Graphics g,string part,RectangleF box)
    {
        XNamespace svg = "http://www.w3.org/2000/svg";
        var root = Template(part,"svg",svg);
        if (root == null) return false;
        var vb = (Attr(root,"viewBox") ?? "").Split(new[]{' ',',','\t'},StringSplitOptions.RemoveEmptyEntries);
        float[] v = new float[4];
        bool valid = vb.Length == 4;
        for(int i=0;valid && i<4;i++) valid = Single.TryParse(vb[i],NumberStyles.Float,CultureInfo.InvariantCulture,out v[i]) && Math.Abs(v[i])<1000000;
        if (!valid) { v[0]=v[1]=0; v[2]=Num(root,"width",100); v[3]=Num(root,"height",100); }
        if(v[2]<1 || v[3]<1) return false;
        var state = g.Save(); bool painted=false;
        try {
            g.SetClip(box,CombineMode.Intersect); g.TranslateTransform(box.X,box.Y); g.ScaleTransform(box.Width/v[2],box.Height/v[3]); g.TranslateTransform(-v[0],-v[1]);
            foreach(var e in root.Descendants().Take(512)) {
                RenderCheck();
                if (e.Ancestors().Any(a=>a!=root && a.Name!=svg+"g")) continue;
                string fill=e.AncestorsAndSelf().Select(a=>Attr(a,"fill")).FirstOrDefault(f=>f!=null) ?? "black";
                Color color;
                if (Regex.IsMatch(fill,@"\A#[0-9a-fA-F]{6}\z")) color=ColorTranslator.FromHtml(fill);
                else {color=Color.FromName(fill); if (!color.IsKnownColor) continue;}
                using (var brush=new SolidBrush(color)) {
                    if(e.Name==svg+"rect") g.FillRectangle(brush,Num(e,"x",0),Num(e,"y",0),Num(e,"width",0),Num(e,"height",0));
                    else if(e.Name==svg+"circle" || e.Name==svg+"ellipse") {
                        float rx=Num(e,"rx",Num(e,"r",0)), ry=Num(e,"ry",rx);
                        g.FillEllipse(brush,Num(e,"cx",0)-rx,Num(e,"cy",0)-ry,rx*2,ry*2);
                    } else if(e.Name==svg+"path") {
                        using (var path = VectorPath(Attr(e,"d"))) {
                            if (path==null) continue;
                            g.FillPath(brush,path);
                        }
                    } else continue;
                    painted=true;
                }
            }
        } finally { g.Restore(state); }
        return painted;
    }
    // Parse numbers and a small drawing vocabulary, never SVG resource references.
    private static GraphicsPath VectorPath(string d)
    {
        if (String.IsNullOrEmpty(d) || d.Length>16384) return null;
        var path=new GraphicsPath();
        bool keep=false;
        try {
            var tokens=Regex.Matches(d,@"[MmLlHhVvCcQqZz]|[-+]?(?:\d*\.\d+|\d+)(?:[eE][-+]?\d+)?|[^\s,]");
            int at=0;
            Func<float> number=()=> {
                float n;
                if(at>=tokens.Count || !Single.TryParse(tokens[at++].Value,NumberStyles.Float,CultureInfo.InvariantCulture,out n) ||
                    !(Math.Abs(n)<1000000)) throw new FormatException();
                return n;
            };
            PointF pos=new PointF(),start=pos;
            char cmd=' ';
            while(at<tokens.Count) {
                if(Char.IsLetter(tokens[at].Value[0])) cmd=tokens[at++].Value[0];
                bool relative=Char.IsLower(cmd);
                float ox=relative?pos.X:0, oy=relative?pos.Y:0;
                Func<PointF> point=()=>new PointF(ox+number(),oy+number());
                PointF next;
                switch(Char.ToUpperInvariant(cmd)) {
                    case 'M': pos=start=point(); path.StartFigure(); cmd=relative?'l':'L'; continue;
                    case 'Z': path.CloseFigure(); pos=start; cmd=' '; continue;
                    case 'L': next=point(); break;
                    case 'H': next=new PointF(ox+number(),pos.Y); break;
                    case 'V': next=new PointF(pos.X,oy+number()); break;
                    case 'C': { var first=point(); var second=point(); next=point(); path.AddBezier(pos,first,second,next); pos=next; continue; }
                    case 'Q': { var q=point(); next=point();
                        path.AddBezier(pos,new PointF((pos.X+2*q.X)/3,(pos.Y+2*q.Y)/3),
                            new PointF((next.X+2*q.X)/3,(next.Y+2*q.Y)/3),next); pos=next; continue; }
                    default: return null;
                }
                path.AddLine(pos,next); pos=next;
            }
            if(path.PointCount==0) return null;
            keep=true; return path;
        }
        catch(FormatException) { return null; }
        finally { if(!keep) path.Dispose(); }
    }

}
