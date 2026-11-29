using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

// Read only root-level streams. No activation of embedded objects, recursive
// storage traversal, disk extraction, or allocation from an unchecked length.
internal sealed partial class PreviewOffice
{
    private static void Need(bool ok) { if (!ok) throw new InvalidDataException(); }
    private static void Span(byte[] b, int p, int n) { Need(p >= 0 && n >= 0 && p <= b.Length - n); }
    private static int U16(byte[] b, int p) { Span(b,p,2); return BitConverter.ToUInt16(b,p); }
    private static int I32(byte[] b, int p) { Span(b,p,4); return BitConverter.ToInt32(b,p); }

    private sealed class Compound
    {
        private readonly PreviewOffice office;
        private readonly byte[] file, directory, mini, miniFat;
        private readonly int side, sectors;
        private readonly int[] fat;
        private readonly Dictionary<string,int> names = new Dictionary<string,int>(StringComparer.OrdinalIgnoreCase);
        private int Offset(int sid) { Need(sid >= 0 && sid < sectors); return (sid + 1) * side; }
        internal Compound(Stream source, PreviewOffice owner)
        {
            office = owner;
            if (source.Length > 32 << 20) throw new NotSupportedException();
            source.Position = 0;
            file = new byte[(int)source.Length];
            Need(PreviewRequest.Read(source,file) == file.Length);
            int version = U16(file,26), shift = U16(file,30);
            Need(U16(file,28) == 65534 && (version == 3 && shift == 9 || version == 4 && shift == 12) &&
                U16(file,32) == 6 && I32(file,56) == 4096);
            side = 1 << shift; sectors = file.Length / side - 1;
            Need(sectors > 0 && file.Length % side == 0);
            fat = new int[sectors];
            int fatCount = I32(file,44), loaded = 0;
            Need(fatCount >= (sectors + side/4 - 1)/(side/4) && fatCount <= sectors);
            var metadata = new HashSet<int>();
            Action<int> load = sid => {
                int p = Offset(sid);
                Need(metadata.Add(sid));
                for (int j = 0; j < side/4 && loaded * (side/4) + j < sectors; ++j)
                    fat[loaded * (side/4) + j] = I32(file,p + j*4);
                loaded++;
            };
            for (int i=0; i<109 && loaded<fatCount; ++i) load(I32(file,76+i*4));
            int dif = I32(file,68);
            while (loaded < fatCount)
            {
                office.VerifyTime();
                int p = Offset(dif); Need(metadata.Add(dif));
                for (int i=0; i<side/4-1 && loaded<fatCount; ++i) load(I32(file,p+i*4));
                dif = I32(file,p+side-4);
            }
            Need((long)loaded*(side/4) >= sectors);
            directory = Chain(I32(file,48), -1, false, 2 << 20);
            Need(directory.Length >= 128 && directory[66] == 5);
            int miniCount = I32(file,64); Need(miniCount >= 0 && miniCount <= sectors);
            miniFat = Chain(I32(file,60), miniCount * side, false, 2 << 20);
            mini = Chain(I32(directory,116), Size(0), false, 16 << 20);
            var pending = new Stack<int>(); pending.Push(I32(directory,76));
            var visited = new HashSet<int>();
            while (pending.Count != 0)
            {
                office.VerifyTime();
                int id = pending.Pop();
                if (id == -1) continue;
                Need(id > 0 && id < directory.Length/128 && visited.Add(id));
                int p = id*128;
                pending.Push(I32(directory,p+68)); pending.Push(I32(directory,p+72));
                if (directory[p+66] != 2) continue;
                int n = U16(directory,p+64);
                Need(n >= 4 && n <= 64 && n%2 == 0 && U16(directory,p+n-2) == 0);
                string name = Encoding.Unicode.GetString(directory,p,n-2);
                Need(!names.ContainsKey(name)); names.Add(name,p);
            }
        }
        private int Size(int p)
        {
            long length = BitConverter.ToInt64(directory,p+120);
            Need(length >= 0 && length <= file.Length);
            return (int)length;
        }
        private byte[] Chain(int sid, int length, bool small, int limit)
        {
            if (length > limit) throw new NotSupportedException();
            if (length == 0) return new byte[0];
            int block = small ? 64 : side;
            var seen = new HashSet<int>();
            using (var output = new MemoryStream(Math.Max(0,length)))
            {
                while (sid != -2)
                {
                    office.VerifyTime();
                    Need(sid >= 0 && seen.Add(sid));
                    int n = length < 0 ? block : Math.Min(block,length-(int)output.Length);
                    Need(n > 0);
                    if (output.Length + n > limit) throw new NotSupportedException();
                    if (small)
                    {
                        Need(sid < miniFat.Length/4 && sid < mini.Length/64);
                        output.Write(mini,sid*64,n);
                        sid = I32(miniFat,sid*4);
                    }
                    else { output.Write(file,Offset(sid),n); sid = fat[sid]; }
                }
                Need(length < 0 || output.Length == length);
                return output.ToArray();
            }
        }
        internal bool Has(string name) { return names.ContainsKey(name); }
        internal byte[] Get(string name)
        {
            int p; Need(names.TryGetValue(name,out p));
            int n = Size(p);
            return Chain(I32(directory,p+116),n,n<4096,16 << 20);
        }
    }
}
