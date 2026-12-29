using System;
using System.Collections.Generic;
using System.Globalization;
using System.Text;

internal sealed partial class PreviewOffice
{
    // BIFF record cursor. Only string character data has an extra encoding
    // byte when it crosses a CONTINUE boundary (not run/extension data).
    private sealed class Biff
    {
        internal readonly byte[] b;
        internal int p, end, id;
        internal Biff(byte[] bytes, int offset) { b=bytes; Record(offset); }
        internal void Record(int offset)
        {
            id=U16(b,offset); int n=U16(b,offset+2); p=offset+4;
            Span(b,p,n); end=p+n;
        }
        internal int Byte()
        {
            if (p == end) { Record(end); Need(id == 0x3c && p < end); }
            return b[p++];
        }
        internal int Short() { int lo=Byte(); return lo | Byte()<<8; }
        internal int Long() { int lo=Short(); return lo | Short()<<16; }
        internal void Skip(int count)
        {
            Need(count >= 0 && count <= b.Length-p);
            while (count > 0)
            {
                if (p == end) { Record(end); Need(id == 0x3c && p < end); }
                int n=Math.Min(count,end-p); p+=n; count-=n;
            }
        }
        internal string String(int count)
        {
            int flags=Byte(), runs=(flags&8)==0?0:Short(), ext=(flags&4)==0?0:Long();
            bool wide=(flags&1)!=0;
            var text=new StringBuilder(Math.Min(count,ExcelCellText+1));
            for (int i=0;i<count;i++)
            {
                if (p==end) { Record(end); Need(id==0x3c && p<end); wide=(Byte()&1)!=0; }
                Need(p < end && (!wide || p+1<end));
                char c=(char)(wide?Short():Byte());
                if (i<=ExcelCellText) text.Append(c);
            }
            Skip(runs*4); Skip(ext); return text.ToString();
        }
    }

    private static double Rk(int rk)
    {
        double value=(rk&2)!=0 ? rk>>2 : BitConverter.Int64BitsToDouble((long)(rk & ~3)<<32);
        return (rk&1)!=0 ? value/100 : value;
    }
    private string BinaryExcel(Compound storage)
    {
        byte[] b=storage.Get(storage.Has("Workbook")?"Workbook":"Book");
        var r=new Biff(b,0);
        if (r.id!=0x809 || r.end-r.p<4 || U16(b,r.p)!=0x600) return Legacy;
        Need(U16(b,r.p+2)==5);
        var strings=new List<string>(); var formats=new List<int>();
        var sheets=new List<KeyValuePair<int,string>>();
        bool epoch1904=false;
        for (;r.id!=10;r.Record(r.end))
        {
            VerifyTime(); int n=r.end-r.p;
            if (r.id==0x2f) return Protected;
            if (r.id==0x22) { Need(n==2); epoch1904=U16(b,r.p)!=0; }
            if (r.id==0xe0) { Need(n>=4); if (formats.Count>=8192) throw new NotSupportedException(); formats.Add(U16(b,r.p+2)); }
            if (r.id==0x85)
            {
                Need(n>=8); int at=I32(b,r.p);
                if (b[r.p+5]!=0) continue; // chart / macro sheets
                r.p+=6; int chars=r.Byte(); Need(chars>0 && chars<=31);
                if (sheets.Count>=SheetLimit) { output.Truncated=true; continue; }
                sheets.Add(new KeyValuePair<int,string>(at,r.String(chars)));
            }
            if (r.id==0xfc)
            {
                Need(n>=8); r.Long(); int count=r.Long(); Need(count>=0);
                for (int i=0;i<count && i<50000;i++)
                {
                    VerifyTime(); strings.Add(r.String(r.Short()));
                }
                if (count>50000) output.Truncated=true;
            }
        }
        output.Add(Local(sheets.Count+" sheets",sheets.Count+" 张工作表")+"\n\n");
        int mergeBudget=512;
        foreach (var entry in sheets)
        {
            var sheet=new Sheet { Name=entry.Value };
            r.Record(entry.Key); Need(r.id==0x809 && r.end-r.p>=4 && U16(b,r.p+2)==0x10);
            int records=0;
            for (r.Record(r.end);r.id!=10;r.Record(r.end))
            {
                VerifyTime();
                if (++records>65536) { sheet.Limited=true; break; }
                int p=r.p,n=r.end-p;
                if (r.id==0x200)
                {
                    Need(n>=12); int rows=I32(b,p+4); Need(rows>=0 && rows<=65536);
                    sheet.Rows=Math.Max(sheet.Rows,rows); sheet.Columns=Math.Max(sheet.Columns,U16(b,p+10));
                    continue;
                }
                if (r.id==0xe5)
                {
                    int count=r.Short(); Need(count*8==n-2);
                    for (int i=0;i<count;i++)
                    {
                        int top=r.Short()+1,bottom=r.Short()+1,left=r.Short()+1,right=r.Short()+1;
                        Need(right<=256); sheet.Merge(ColumnLabel(left)+top+":"+ColumnLabel(right)+bottom,ref mergeBudget);
                    }
                    continue;
                }
                if (r.id!=0xfd && r.id!=0x203 && r.id!=0x27e && r.id!=0xbd && r.id!=0x205 &&
                    r.id!=6 && r.id!=0x204) continue;
                Need(n>=6);
                int row=U16(b,p)+1, col=U16(b,p+2)+1, cells=r.id==0xbd ? (n-6)/6 : 1;
                Need(col<=256 && cells>=1 && cells<=257-col);
                if (r.id==0xbd) Need(n==6+cells*6 && U16(b,r.end-2)==col+cells-2);
                sheet.Rows=Math.Max(sheet.Rows,row); sheet.Columns=Math.Max(sheet.Columns,col+cells-1);
                if (row>RowLimit || col>ExcelColumns) { sheet.Limited=true; continue; }
                for (int i=0;i<cells && col+i<=ExcelColumns;i++)
                {
                    int xf=U16(b,p+4+i*6), v=p+6+i*6;
                    string value="", type="number"; double number=0;
                    if (r.id==0xfd)
                    {
                        Need(n==10); int index=I32(b,v); Need(index>=0);
                        if (index>=strings.Count) { Need(output.Truncated); value="…"; }
                        else value=strings[index];
                        type="text";
                    }
                    else if (r.id==0x204) { r.p=v; value=r.String(r.Short()); type="text"; }
                    else if (r.id==0x27e || r.id==0xbd) { Need(v<=r.end-4); number=Rk(I32(b,v)); }
                    else if (r.id==0x205)
                    {
                        Need(n==8); type=b[v+1]==0?"boolean":"error";
                        value=type=="error"?"#ERROR":b[v]==0?"FALSE":"TRUE";
                    }
                    else
                    {
                        Need(v<=r.end-8);
                        if (r.id==6 && U16(b,v+6)==65535)
                        {
                            int kind=b[v]; Need(kind<=3); type=kind==1?"boolean":kind==2?"error":"text";
                            if (kind==0)
                            {
                                r.Record(r.end); Need(r.id==0x207); value=r.String(r.Short());
                            }
                            else if (kind==1) value=b[v+2]==0?"FALSE":"TRUE";
                            else if (kind==2) value="#ERROR";
                        }
                        else number=BitConverter.ToDouble(b,v);
                    }
                    if (type=="number")
                    {
                        int fmt=xf<formats.Count?formats[xf]:0;
                        double serial=epoch1904?number+1462:number<60?number+1:number;
                        if ((fmt>=14 && fmt<=22 || fmt>=45 && fmt<=47) && serial>=0 && serial<2958465)
                        {
                            type="date";
                            // Excel preserves the fictitious 1900-02-29 for serial 60.
                            var date=DateTime.FromOADate(serial);
                            value=(!epoch1904 && number>=60 && number<61 ? "1900-02-29" :
                                date.ToString("yyyy-MM-dd",CultureInfo.InvariantCulture)) + date.ToString(" HH:mm:ss",CultureInfo.InvariantCulture);
                        }
                        else value=number.ToString("G15",CultureInfo.InvariantCulture);
                    }
                    string[] values;
                    if (!sheet.Cells.TryGetValue(row,out values)) sheet.Cells.Add(row,values=new string[ExcelColumns]);
                    values[col+i-1]=value;
                    if (cellHintBudget>0)
                    {
                        --cellHintBudget;
                        sheet.Hints.Add(new CellHint { row=row,column=col+i,type=type,align=type=="text"?"left":"right",
                            header=row==1 && type=="text" });
                    }
                }
            }
            WriteSheet(sheet); if (output.Full) break;
        }
        return null;
    }
}
