using System;
using System.Diagnostics;
using System.IO;
using System.Text;

// A POSIX ustar regular member is a byte range, not a shell/glob selector.
// Don't interpret extension records (pax/GNU/sparse): delegate the *whole*
// catalog to the sandboxed system reader rather than mixing interpretations.
internal static class PreviewTar
{
    private static readonly Encoding Utf8 = new UTF8Encoding(false, true);

    private static string Field(byte[] block, int start, int width)
    {
        int end = start;
        while (end < start + width && block[end] != 0) ++end;
        for (int i = end; i < start + width; ++i)
            if (block[i] != 0) throw new InvalidDataException();
        return Utf8.GetString(block, start, end - start);
    }

    private static long Octal(byte[] block, int start, int width)
    {
        long value = 0;
        int i = start, end = start + width;
        while (i < end && block[i] == 32) ++i;
        int first = i;
        while (i < end && block[i] >= '0' && block[i] <= '7') value = value * 8 + block[i++] - '0';
        if (first == i) return -1;
        while (i < end && (block[i] == 0 || block[i] == 32)) ++i;
        return i == end ? value : -1;
    }

    internal static bool TryRead(FileStream source, Func<bool> current, out PreviewOverview.Summary result,
        int archiveRows = PreviewOverview.RowLimit)
    {
        result = new PreviewOverview.Summary("7z", archiveRows);
        source.Position = 0;
        var block = new byte[512];
        var clock = Stopwatch.StartNew();
        while (source.Length - source.Position >= 512)
        {
            if (!current()) throw new TimeoutException();
            if (result.total == 4096 || clock.ElapsedMilliseconds >= 500)
            {
                result.truncated = true;
                result.timedOut = clock.ElapsedMilliseconds >= 500;
                return true;
            }
            if (PreviewRequest.Read(source, block) != 512) throw new InvalidDataException();
            if (Array.TrueForAll(block, b => b == 0))
                return PreviewRequest.Read(source, block) == 512 && Array.TrueForAll(block, b => b == 0);
            if (Encoding.ASCII.GetString(block, 257, 8) != "ustar\0" + "00") return false;
            int sum = 0;
            for (int i = 0; i < 512; ++i) sum += i >= 148 && i < 156 ? 32 : block[i];
            if (sum != Octal(block, 148, 8)) throw new InvalidDataException();
            int type = block[156];
            if (type != 0 && (type < '0' || type > '6')) return false;
            bool regular = type == 0 || type == '0';
            long size = Octal(block, 124, 12);
            if (size < 0 || !regular && size != 0) return false;
            long padded = (size + 511) & ~511L;
            if (padded > source.Length - source.Position) throw new InvalidDataException();
            string name;
            try
            {
                string prefix = Field(block, 345, 155);
                name = (prefix == "" ? "" : prefix + "/") + Field(block, 0, 100);
            }
            catch (DecoderFallbackException) { return false; }
            if (name.Length == 0) throw new InvalidDataException();
            var row = new PreviewOverview.Row { name = PreviewOverview.DisplayName(name), directory = type == '5',
                link = type == '1' || type == '2', size = size };
            string selector = name;
            while (selector.StartsWith("./", StringComparison.Ordinal)) selector = selector.Substring(2);
            if (regular && block[157] == 0 && size <= PreviewRequest.ArchiveEntryLimit && PreviewRequest.SafeEntryName(selector))
            {
                row.Selector = selector;
                row.StoredOffset = source.Position;
            }
            result.AddArchive(row);
            source.Position += padded;
        }
        return false;
    }
}
