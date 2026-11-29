using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

internal sealed partial class PreviewOffice
{
    // The paragraph mark's physical offset selects its PAPX page and run.
    // Styles 1..9 have fixed indexes for Word's built-in heading levels.
    private static int RunIndex(byte[] b, int baseOffset, int count, int fc)
    {
        int lo = 0, hi = count;
        if (fc < I32(b,baseOffset) || fc >= I32(b,baseOffset+count*4)) return -1;
        while (lo+1 < hi)
        {
            int mid = (lo+hi)/2;
            if (fc < I32(b,baseOffset+mid*4)) hi=mid; else lo=mid;
        }
        return lo;
    }
    private static int WordHeading(byte[] word, byte[] table, int pairs, int fc)
    {
        int pair = pairs+2+13*8, at = I32(word,pair), n = I32(word,pair+4);
        if (n == 0) return 0;
        Span(table,at,n); Need(n>=4 && (n-4)%8==0);
        int count=(n-4)/8, index=RunIndex(table,at,count,fc);
        if (index<0) return 0;
        int pn=I32(table,at+(count+1+index)*4);
        Need(pn>=0 && pn<word.Length/512);
        int page=pn*512, runs=word[page+511]; Need(runs>=1 && runs<=29);
        index=RunIndex(word,page,runs,fc);
        if (index<0) return 0;
        int props=2*word[page+4*(runs+1)+13*index];
        if (props==0) return 0;
        Need(props>=4*(runs+1)+13*runs && props<=507);
        int style=U16(word,page+props+(word[page+props]==0?2:1));
        return style>=1 && style<=9 ? Math.Min(6,style) : 0;
    }

    private string BinaryWord(Compound storage)
    {
        byte[] word = storage.Get("WordDocument");
        Need(U16(word,0) == 0xa5ec);
        int flags = U16(word,10);
        if ((flags & 0x8100) != 0) return Protected;
        if (U16(word,2) < 0xc1) return Legacy;
        byte[] table = storage.Get((flags & 0x200) == 0 ? "0Table" : "1Table");
        int lw = 34 + 2*U16(word,32), pairs = lw + 2 + 4*U16(word,lw);
        Need(U16(word,pairs) >= 34);
        int main = I32(word,lw+14), fc = pairs+2+33*8;
        int p = I32(word,fc), length = I32(word,fc+4);
        Span(table,p,length); Need(main >= 0);
        int end = p+length;
        while (p < end && table[p] == 1) { VerifyTime(); p += 3+U16(table,p+1); }
        Need(p <= end-5 && table[p] == 2);
        int plc = I32(table,p+1); p += 5;
        Need(plc == end-p && plc >= 4 && (plc-4)%12 == 0 && I32(table,p) == 0);
        int pieces = (plc-4)/12, descriptors = p+4*(pieces+1);
        Need(I32(table,p+4*pieces) >= main);
        var text = new StringBuilder();
        var headings = new Dictionary<int,int>();
        for (int i=0; i<pieces; ++i)
        {
            VerifyTime();
            int start = I32(table,p+4*i), next = I32(table,p+4*i+4);
            Need(next >= start);
            if (start >= main) break;
            int count = Math.Min(next,main)-start;
            int addr = I32(table,descriptors+8*i+2);
            Need(addr >= 0);
            bool ansi = (addr & 0x40000000) != 0;
            addr &= 0x3fffffff;
            if (ansi) addr /= 2;
            int width = ansi ? 1 : 2;
            Need(addr <= word.Length && count <= (word.Length-addr)/width);
            int take = Math.Min(count,PreviewEdit.TextLimit-text.Length);
            string piece = (ansi ? Encoding.GetEncoding(1252) : Encoding.Unicode).GetString(word,addr,take*width);
            for (int mark=piece.IndexOf('\r'); mark>=0; mark=piece.IndexOf('\r',mark+1))
            {
                if ((mark & 255)==0) VerifyTime();
                int level=WordHeading(word,table,pairs,addr+width*mark);
                if (level!=0) headings.Add(text.Length+mark,level);
            }
            text.Append(piece);
            if (take < count) { output.Truncated = true; break; }
        }
        // Do not surface hidden field instructions; keep only their visible result.
        int fields = 0; bool[] result = new bool[32];
        var para = new StringBuilder();
        string body = text.ToString();
        for (int i=0; i<body.Length; ++i)
        {
            char c=body[i];
            if (c == 19) { Need(fields < result.Length); result[fields++] = false; continue; }
            if (c == 20 && fields > 0) { result[fields-1] = true; continue; }
            if (c == 21 && fields > 0) { --fields; continue; }
            if (Array.IndexOf(result,false,0,fields) >= 0) continue;
            if (c == '\r' || c == '\v' || c == '\f' || c == 7)
            {
                if (para.Length > 0)
                {
                    int level;
                    string prefix = headings.TryGetValue(i,out level) ? new string('#',level)+" " : "";
                    output.Add(prefix+output.Text(para.ToString())+"\n\n");
                }
                para.Clear();
                if (output.Full) break;
            }
            else if (!Char.IsControl(c) || c == '\t') para.Append(c);
        }
        if (para.Length > 0) output.Add(output.Text(para.ToString()));
        return null;
    }

    private struct Atom
    {
        internal int type, data, end, version, instance;
        internal Atom(byte[] b, int p, int limit)
        {
            Need(p >= 0 && p <= limit-8 && limit <= b.Length);
            int flags = U16(b,p); type = U16(b,p+2); data = p+8;
            version = flags & 15; instance = flags >> 4;
            int n = I32(b,p+4); Need(n >= 0 && n <= limit-data); end = data+n;
        }
    }
    private void SlideText(byte[] b, Atom atom, List<string> texts, int depth, ref int budget)
    {
        VerifyTime();
        if (depth > 48) throw new NotSupportedException();
        if (atom.type == 4000 || atom.type == 4008)
        {
            int width = atom.type == 4000 ? 2 : 1;
            int n = atom.end-atom.data;
            Need(n%width == 0);
            int take = Math.Min(budget,n/width);
            if (take < n/width) output.Truncated = true;
            budget -= take;
            if (take > 0) texts.Add((width == 2 ? Encoding.Unicode : Encoding.GetEncoding(28591))
                .GetString(b,atom.data,take*width));
        }
        else if (atom.version == 15)
            for (int p=atom.data; p<atom.end;)
            {
                var child = new Atom(b,p,atom.end); p = child.end;
                SlideText(b,child,texts,depth+1,ref budget);
            }
    }
    private string BinarySlides(Compound storage)
    {
        byte[] cur = storage.Get("Current User");
        var user = new Atom(cur,0,cur.Length);
        Need(user.type == 4086 && user.end >= 20);
        if (I32(cur,12) == unchecked((int)0xf3d1c4df)) return Protected;
        Need(I32(cur,12) == unchecked((int)0xe391c05f));
        byte[] b = storage.Get("PowerPoint Document");
        int edit = I32(cur,16), document = -1;
        var persist = new Dictionary<int,int>();
        var edits = new HashSet<int>();
        do
        {
            VerifyTime(); Need(edits.Add(edit));
            var e = new Atom(b,edit,b.Length);
            Need(e.type == 4085 && e.end-e.data >= 28);
            if (e.end-e.data >= 32 && I32(b,e.data+28) != 0) return Protected;
            if (document < 0) document = I32(b,e.data+16);
            var dir = new Atom(b,I32(b,e.data+12),b.Length);
            Need(dir.type == 6002 || dir.type == 6001);
            for (int p=dir.data; p<dir.end;)
            {
                VerifyTime();
                int h = I32(b,p), id = h & 0xfffff, n = (int)((uint)h >> 20); p += 4;
                Need(n > 0 && n <= (dir.end-p)/4);
                for (int i=0; i<n; ++i,p+=4)
                {
                    if (persist.Count >= 65536) throw new NotSupportedException();
                    if (!persist.ContainsKey(id+i)) persist.Add(id+i,I32(b,p));
                }
            }
            edit = I32(b,e.data+8);
        } while (edit != 0);
        int address; Need(persist.TryGetValue(document,out address));
        var doc = new Atom(b,address,b.Length); Need(doc.type == 1000);
        var pages = new List<List<string>>();
        int budget = PreviewEdit.TextLimit;
        for (int p=doc.data; p<doc.end;)
        {
            VerifyTime();
            var list = new Atom(b,p,doc.end); p = list.end;
            if (list.type != 4080 || list.instance != 0) continue;
            List<string> page = null;
            for (int j=list.data; j<list.end;)
            {
                var a = new Atom(b,j,list.end); j = a.end;
                if (a.type == 1011)
                {
                    if (pages.Count >= SlideLimit) { output.Truncated = true; break; }
                    Need(a.end-a.data >= 4 && persist.TryGetValue(I32(b,a.data),out address));
                    var slide = new Atom(b,address,b.Length); Need(slide.type == 1006);
                    page = new List<string>(); pages.Add(page);
                    SlideText(b,slide,page,0,ref budget);
                }
                else if (page != null) SlideText(b,a,page,0,ref budget);
            }
        }
        for (int i=0; i<pages.Count; ++i)
        {
            var page = pages[i]; string title = page.Count == 0 ? "" : page[0];
            slideHints.Add(new { index=i+1, title=PlainHint(title,160), snippet=PlainHint(page.Count>1?page[1]:title,240) });
            string number = (i+1)+"/"+pages.Count;
            output.Add("## "+Local("Slide "+number,"第 "+number+" 页")+(title==""?"":" · "+output.Text(title))+"\n\n");
            for (int j=1; j<page.Count && !output.Full; ++j) output.Add("- "+output.Text(page[j])+"\n");
            output.Add("\n");
        }
        return null;
    }
}
