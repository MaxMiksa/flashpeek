using System;
using System.Collections.Generic;
using System.IO;
using System.Text;

internal sealed partial class PreviewRequest
{
    internal const int GraphvizSourceLimit = 64 * 1024;

    private static bool IsGraphviz(string ext) { return ext == "dot" || ext == "gv"; }

    private static string StageGraphviz(FileStream source, long size, string ext, Dictionary<string, object> data)
    {
        // Stage inert source from the pinned read-only handle. Do not parse DOT,
        // run Graphviz, or resolve anything mentioned in the file.
        var bytes = new byte[(int)Math.Min(size, GraphvizSourceLimit)];
        int count = Read(source, bytes);
        if (count != bytes.Length || source.Length != size) return "file-unavailable";
        bool truncated = size > count;
        int bom = 0;
        Encoding encoding = Utf8;
        string encodingName = "utf-8";
        bool bigEndian;
        if (count >= 4 && (bytes[0] == 0xFF && bytes[1] == 0xFE && bytes[2] == 0 && bytes[3] == 0 ||
            bytes[0] == 0 && bytes[1] == 0 && bytes[2] == 0xFE && bytes[3] == 0xFF))
        {
            bigEndian = bytes[0] == 0;
            encoding = new UTF32Encoding(bigEndian, false, true);
            encodingName = bigEndian ? "utf-32be" : "utf-32le";
            bom = 4;
        }
        else if (count >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF) bom = 3;
        else if (count >= 2 && (bytes[0] == 0xFF && bytes[1] == 0xFE || bytes[0] == 0xFE && bytes[1] == 0xFF))
        {
            bigEndian = bytes[0] == 0xFE;
            encoding = new UnicodeEncoding(bigEndian, false, true);
            encodingName = bigEndian ? "utf-16be" : "utf-16le";
            bom = 2;
        }
        else if (DetectUtf16Lane(bytes, count, out bigEndian))
        {
            encoding = new UnicodeEncoding(bigEndian, false, true);
            encodingName = bigEndian ? "utf-16be" : "utf-16le";
        }

        var chars = new char[count - bom];
        int length;
        try
        {
            // Only an oversized prefix may end mid-character. An entire file
            // must flush successfully; never replace malformed input silently.
            length = encoding.GetDecoder().GetChars(bytes, bom, count - bom, chars, 0, !truncated);
        }
        catch (DecoderFallbackException) { return "invalid-text"; }

        int utf8Bytes = 0, end = length;
        for (int i = 0; i < length; i++)
        {
            char c = chars[i];
            if ((Char.IsControl(c) && c != '\t' && c != '\r' && c != '\n' && c != '\f') ||
                c == '\uFFFE' || c == '\uFFFF') return "invalid-text";
            bool pair = Char.IsHighSurrogate(c); // Strict decoding guarantees a complete pair.
            utf8Bytes += pair ? 4 : c < 0x80 ? 1 : c < 0x800 ? 2 : 3;
            if (utf8Bytes > GraphvizSourceLimit && end == length) end = i;
            if (pair) i++;
        }
        truncated |= end != length;
        data["body"] = new string(chars, 0, end);
        data["ext"] = ext;
        data["encoding"] = encodingName;
        data["truncated"] = truncated;
        return null;
    }
}
