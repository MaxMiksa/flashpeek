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
        private readonly Stream file;
        private readonly byte[] directory, mini, miniFat;
        private readonly int side, sectors;
        private readonly int[] fat;
        private readonly HashSet<int> claimed = new HashSet<int>(), claimedMini = new HashSet<int>();
        private readonly Dictionary<string,int> names = new Dictionary<string,int>(StringComparer.OrdinalIgnoreCase);
        private int Offset(int sid) { Need(sid >= 0 && sid < sectors); return (sid + 1) * side; }
        private void ReadAt(int offset, byte[] dest, int start, int count)
        {
            file.Position = offset;
            while (count > 0)
            {
                int n = file.Read(dest,start,count);
                Need(n > 0);
                start += n; count -= n;
            }
        }
        internal Compound(Stream source, PreviewOffice owner)
        {
            office = owner;
            if (source.Length > 32 << 20) throw new NotSupportedException();
            file = source;
            var header = new byte[512];
            ReadAt(0,header,0,header.Length);
            int version = U16(header,26), shift = U16(header,30);
            Need(U16(header,28) == 65534 && (version == 3 && shift == 9 || version == 4 && shift == 12) &&
                U16(header,32) == 6 && I32(header,56) == 4096);
            side = 1 << shift; sectors = (int)(file.Length / side) - 1;
            Need(sectors > 0 && file.Length % side == 0);
            fat = new int[sectors];
            int fatCount = I32(header,44), loaded = 0;
            Need(fatCount >= (sectors + side/4 - 1)/(side/4) && fatCount <= sectors);
            byte[] fatBlock = new byte[side], difBlock = new byte[side];
            Action<int> load = sid => {
                office.VerifyTime();
                Need(claimed.Add(sid));
                ReadAt(Offset(sid),fatBlock,0,side);
                for (int j = 0; j < side/4 && loaded * (side/4) + j < sectors; ++j)
                    fat[loaded * (side/4) + j] = I32(fatBlock,j*4);
                loaded++;
            };
            for (int i=0; i<109 && loaded<fatCount; ++i) load(I32(header,76+i*4));
            int dif = I32(header,68);
            while (loaded < fatCount)
            {
                office.VerifyTime();
                Need(claimed.Add(dif)); ReadAt(Offset(dif),difBlock,0,side);
                for (int i=0; i<side/4-1 && loaded<fatCount; ++i) load(I32(difBlock,i*4));
                dif = I32(difBlock,side-4);
            }
            Need((long)loaded*(side/4) >= sectors);
            directory = Chain(I32(header,48), -1, false, 2 << 20);
            Need(directory.Length >= 128 && directory[66] == 5);
            int miniCount = I32(header,64); Need(miniCount >= 0 && miniCount <= sectors);
            miniFat = Chain(I32(header,60), miniCount * side, false, 2 << 20);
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
            // No sector can belong to two streams, including the FAT,
            // directory and mini-stream. This also catches circular chains.
            var seen = small ? claimedMini : claimed;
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
                    else {
                        int at = (int)output.Length;
                        output.SetLength(at+n);
                        ReadAt(Offset(sid),output.GetBuffer(),at,n);
                        output.Position = at+n;
                        sid = fat[sid];
                    }
                }
                Need(length < 0 || output.Length == length);
                return output.Capacity == output.Length ? output.GetBuffer() : output.ToArray();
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
