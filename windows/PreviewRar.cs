using System;
using System.IO;
using System.Text;
using System.Diagnostics;

// RARLAB's RAR 5 format notes and UnRAR's legacy header layout. Only headers are read.
internal static class PreviewRar
{
    private static readonly UTF8Encoding Utf8 = new UTF8Encoding(false, true);

    internal static string Read(Stream source, Func<bool> current, out PreviewOverview.Summary summary,
        int archiveRows = PreviewOverview.RowLimit)
    {
        summary = new PreviewOverview.Summary("rar", archiveRows);
        var clock = Stopwatch.StartNew();
        byte[] signature = { 0x52, 0x61, 0x72, 0x21, 0x1a, 7 };
        foreach (byte expected in signature)
            if (source.ReadByte() != expected) throw new InvalidDataException();
        int version = source.ReadByte();
        if (version != 0 && (version != 1 || source.ReadByte() != 0)) throw new InvalidDataException();
        return version == 0 ? Read4(source, current, clock, summary) : Read5(source, current, clock, summary);
    }

    private static string Read4(Stream source, Func<bool> current, Stopwatch clock, PreviewOverview.Summary result)
    {
        var header = new byte[65535];
        for (int blocks = 0, headerBytes = 0; ; ++blocks)
        {
            if (!CheckBudget(current, clock, blocks, headerBytes, result)) return null;
            // Older RAR4 writers did not always append an end block.
            if (source.Position == source.Length && blocks > 0) return null;
            Fill(source, header, 0, 7);
            int type = header[2], flags = U16(header, 3), length = U16(header, 5);
            if (length < 7 || (blocks == 0) != (type == 0x73)) throw new InvalidDataException();
            Fill(source, header, 7, length - 7);
            headerBytes += length;
            if (U16(header, 0) != (PreviewOverview.Crc(header, 2, length - 2) & 0xffff)) throw new InvalidDataException();
            ulong packed = 0;
            if ((flags & 0x8000) != 0)
            {
                if (length < 11) throw new InvalidDataException();
                packed = U32(header, 7);
            }
            if (type == 0x73)
            {
                if (length < 13 || packed != 0) throw new InvalidDataException();
                if ((flags & 0x80) != 0) return "archive-encrypted";
                result.truncated = (flags & 1) != 0; // catalog covers this volume only
            }
            else if (type == 0x74 || type == 0x7a)
            {
                bool large = (flags & 0x100) != 0;
                int nameStart = large ? 40 : 32;
                if (length < nameStart) throw new InvalidDataException();
                int nameBytes = U16(header, 26);
                if (nameBytes == 0 || nameBytes > length - nameStart) throw new InvalidDataException();
                packed = U32(header, 7);
                ulong size = U32(header, 11);
                if (large) { packed |= (ulong)U32(header, 32) << 32; size |= (ulong)U32(header, 36) << 32; }
                if (type == 0x74)
                {
                    if (!large && size == UInt32.MaxValue || size == UInt64.MaxValue) { size = 0; result.truncated = true; }
                    uint attrs = U32(header, 28);
                    bool directory = (flags & 0xe0) == 0xe0 ||
                        (header[15] <= 2 ? (attrs & 0x10) != 0 : (attrs & 0xf000) == 0x4000);
                    bool regular = header[15] <= 2 ? (attrs & 0x458) == 0 :
                        header[15] == 3 && (attrs & 0xf000) == 0x8000;
                    Add(result, Name4(header, nameStart, nameBytes, (flags & 0x200) != 0).Replace('\\', '/'), directory,
                        (flags & 4) != 0, size, packed, (flags & 3) != 0, regular,
                        source.Position, header[25] == 0x30 && (flags & 0x8010) == 0x8000 ? (uint?)U32(header,16) : null);
                }
            }
            else if (type == 0x7b)
            {
                if (packed != 0) throw new InvalidDataException();
                result.truncated |= (flags & 1) != 0;
                return null;
            }
            Skip(source, packed);
        }
    }

    private static string Read5(Stream source, Func<bool> current, Stopwatch clock, PreviewOverview.Summary result)
    {
        var header = new byte[4096];
        int headerBytes = 0;
        bool main = false;
        for (int blocks = 0; ; ++blocks)
        {
            if (!CheckBudget(current, clock, blocks, headerBytes, result)) return null;
            Fill(source, header, 0, 4);
            uint crc = U32(header, 0);
            int count = 0, b;
            do
            {
                b = source.ReadByte();
                if (b < 0 || count == 3) throw new InvalidDataException();
                header[count++] = (byte)b;
            } while ((b & 128) != 0);
            int pos = 0, length = (int)VInt(header, ref pos, count);
            if (length < 2) throw new InvalidDataException();
            int end = count + length;
            if (header.Length < end) Array.Resize(ref header, end);
            Fill(source, header, count, length);
            headerBytes += end + 4;
            if (PreviewOverview.Crc(header, 0, end) != crc) throw new InvalidDataException();
            ulong type = VInt(header, ref pos, end), flags = VInt(header, ref pos, end);
            ulong extra = (flags & 1) != 0 ? VInt(header, ref pos, end) : 0;
            ulong packed = (flags & 2) != 0 ? VInt(header, ref pos, end) : 0;
            if (extra > (ulong)(end - pos) || packed > (ulong)(source.Length - source.Position)) throw new InvalidDataException();
            int fields = end - (int)extra;
            if (type == 4 && blocks == 0)
            {
                VInt(header, ref pos, fields); // algorithm
                ulong encryption = VInt(header, ref pos, fields);
                Advance(ref pos, 17 + ((encryption & 1) != 0 ? 12 : 0), fields);
                return "archive-encrypted";
            }
            if (type == 1 && blocks == 0)
            {
                ulong archiveFlags = VInt(header, ref pos, fields);
                if ((archiveFlags & 2) != 0) VInt(header, ref pos, fields);
                main = true;
                result.truncated = (archiveFlags & 1) != 0;
            }
            else if (!main || type == 1 || type == 4) throw new InvalidDataException();
            else if (type == 2)
            {
                ulong fileFlags = VInt(header, ref pos, fields), size = VInt(header, ref pos, fields);
                ulong attrs = VInt(header, ref pos, fields);
                if ((fileFlags & 2) != 0) Advance(ref pos, 4, fields);
                uint? dataCrc = null;
                if ((fileFlags & 4) != 0) { Advance(ref pos, 4, fields); dataCrc = U32(header, pos-4); }
                ulong compression = VInt(header, ref pos, fields), host = VInt(header, ref pos, fields);
                ulong nameLength = VInt(header, ref pos, fields);
                if (nameLength == 0 || nameLength > (ulong)(fields - pos)) throw new InvalidDataException();
                string name = Utf8.GetString(header, pos, (int)nameLength);
                bool encrypted = false, regular = host == 0 ? (attrs & 0x458) == 0 : host == 1 && (attrs & 0xf000) == 0x8000;
                for (pos = fields; pos < end;)
                {
                    ulong recordSize = VInt(header, ref pos, end);
                    if (recordSize == 0 || recordSize > (ulong)(end - pos)) throw new InvalidDataException();
                    int next = pos + (int)recordSize;
                    ulong record = VInt(header, ref pos, next);
                    encrypted |= record == 1;
                    if (record == 5 || record > 6 || record == 0) regular = false;
                    pos = next;
                }
                if ((fileFlags & 8) != 0) { size = 0; result.truncated = true; }
                Add(result, name, (fileFlags & 1) != 0, encrypted, size, packed, (flags & 24) != 0, regular,
                    source.Position, (compression & 0x3ff) <= 1 && (fileFlags & ~7UL) == 0 && (flags & ~7UL) == 0 ? dataCrc : null);
            }
            else if (type == 5)
            {
                if (packed != 0) throw new InvalidDataException();
                result.truncated |= (VInt(header, ref pos, fields) & 1) != 0;
                return null;
            }
            else if (type != 3 && (flags & 4) == 0) return "archive-unavailable";
            Skip(source, packed);
        }
    }

    private static string Name4(byte[] header, int start, int length, bool unicode)
    {
        var fallback = Encoding.GetEncoding(System.Globalization.CultureInfo.CurrentCulture.TextInfo.OEMCodePage);
        if (!unicode) return fallback.GetString(header, start, length);
        int zero = Array.IndexOf(header, (byte)0, start, length), end = start + length;
        if (zero < 0) return Utf8.GetString(header, start, length);
        int src = zero + 1;
        if (src >= end) return fallback.GetString(header, start, zero - start);
        int high = header[src++] << 8, flags = 0, left = 0;
        var name = new StringBuilder();
        while (src < end && name.Length <= 2048)
        {
            if (left == 0) { flags = header[src++]; left = 4; }
            int mode = (flags >> (2 * --left)) & 3;
            int index = src;
            Advance(ref src, mode == 2 ? 2 : 1, end);
            int value = header[index];
            if (mode == 0) name.Append((char)value);
            else if (mode == 1) name.Append((char)(high | value));
            else if (mode == 2) name.Append((char)(value | (header[index + 1] << 8)));
            else
            {
                int adjust = 0, prefix = 0, run = (value & 127) + 2;
                if ((value & 128) != 0) { index = src; Advance(ref src, 1, end); adjust = header[index]; prefix = high; }
                if (run > zero - start - name.Length) throw new InvalidDataException();
                for (int i = 0; i < run; i++)
                    name.Append((char)(prefix | ((header[start + name.Length] + adjust) & 255)));
            }
        }
        return name.ToString();
    }

    private static void Add(PreviewOverview.Summary result, string name, bool directory, bool encrypted,
        ulong size, ulong packed, bool split, bool regular, long offset, uint? storedCrc)
    {
        if (name.Length == 0 || size > Int64.MaxValue || packed > Int64.MaxValue) throw new InvalidDataException();
        result.truncated |= split;
        var row = new PreviewOverview.Row { name = PreviewOverview.DisplayName(name),
            directory = directory, encrypted = encrypted, size = (long)size, packed = (long)packed,
            Selector = regular && !directory && !encrypted && !split && size <= PreviewRequest.ArchiveEntryLimit &&
                packed <= PreviewRequest.ArchiveEntryLimit && PreviewRequest.SafeEntryName(name) ? name : null };
        if (row.Selector != null && storedCrc.HasValue && size == packed)
        {
            row.StoredOffset = offset;
            row.StoredCrc = storedCrc;
        }
        result.AddArchive(row);
    }

    private static bool CheckBudget(Func<bool> current, Stopwatch clock, int blocks, int bytes, PreviewOverview.Summary result)
    {
        if (!current()) throw new TimeoutException();
        bool timedOut = clock.ElapsedMilliseconds >= 600;
        if (!timedOut && blocks <= PreviewOverview.CatalogEntryLimit && bytes < 8 * 1024 * 1024) return true;
        if (result.total == 0) { if (timedOut) throw new TimeoutException(); throw new NotSupportedException(); }
        result.truncated = true;
        result.timedOut = timedOut;
        return false;
    }

    private static void Fill(Stream source, byte[] buffer, int start, int count)
    {
        for (int got; count > 0; start += got, count -= got)
        {
            got = source.Read(buffer, start, count);
            if (got == 0) throw new InvalidDataException();
        }
    }

    private static void Advance(ref int pos, int count, int end)
    {
        if (count > end - pos) throw new InvalidDataException();
        pos += count;
    }

    private static void Skip(Stream source, ulong count)
    {
        if (count > (ulong)(source.Length - source.Position)) throw new InvalidDataException();
        source.Position += (long)count;
    }

    private static ulong VInt(byte[] bytes, ref int pos, int end)
    {
        ulong value = 0;
        for (int shift = 0; shift <= 63 && pos < end; shift += 7)
        {
            int b = bytes[pos++];
            if (shift == 63 && b > 1) break;
            value |= (ulong)(b & 127) << shift;
            if ((b & 128) == 0) return value;
        }
        throw new InvalidDataException();
    }

    private static ushort U16(byte[] bytes, int offset) { return BitConverter.ToUInt16(bytes, offset); }
    private static uint U32(byte[] bytes, int offset) { return BitConverter.ToUInt32(bytes, offset); }
}
