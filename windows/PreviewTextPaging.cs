using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Text;
using System.Web.Script.Serialization;

internal sealed partial class PreviewRequest
{
    private TextSession textPaging;
    private sealed class TextSession
    {
        internal string Encoding;
        internal int Bom, HeadEnd;
        internal long Size, Start, End, Revision;
        internal PreviewEdit.Version Version;

        internal object Page(string mode, long start, long end)
        {
            return new { totalBytes = Size, chunkStart = start, chunkEnd = end,
                hasPrevious = start != 0, hasNext = end < Size, mode };
        }

        internal bool Legacy { get { return Encoding == "gb18030" || Encoding == "gbk"; } }
        internal bool Wide { get { return Encoding == "utf-16le" || Encoding == "utf-16be"; } }
        internal Encoding Codec()
        {
            return Legacy ? System.Text.Encoding.GetEncoding(Encoding == "gbk" ? 936 : 54936,
                EncoderFallback.ExceptionFallback, DecoderFallback.ExceptionFallback) :
                Wide ? (Encoding)new UnicodeEncoding(Encoding == "utf-16be", false, true) : Utf8;
        }

        // Input starts at a known character boundary. A zero return means that
        // the last character needs bytes beyond this buffer.
        internal int Complete(byte[] bytes, int at, int count)
        {
            int first = bytes[at], width = 1;
            if (Wide)
            {
                if (count - at < 2) return 0;
                int high = Encoding == "utf-16be" ? first : bytes[at + 1];
                width = high >= 0xd8 && high <= 0xdb ? 4 : 2;
            }
            else if (Legacy)
            {
                if (first >= 0x81 && first <= 0xfe)
                {
                    if (count - at < 2) return 0;
                    int second = bytes[at + 1];
                    width = Encoding == "gb18030" && second >= '0' && second <= '9' ? 4 : 2;
                }
            }
            else if (first >= 0xc2)
                width = first < 0xe0 ? 2 : first < 0xf0 ? 3 : 4;
            return width <= count - at ? width : 0;
        }

        internal int Prefix(byte[] bytes, int count)
        {
            // The decoder just validated the prefix. For UTF encodings only
            // an incomplete character at the end can have been buffered.
            if (!Legacy && count > Bom)
            {
                if (Wide)
                {
                    int end = count - (count - Bom) % 2;
                    if (end == Bom) return end;
                    int high = bytes[end - (Encoding == "utf-16be" ? 2 : 1)];
                    return high >= 0xd8 && high <= 0xdb ? end - 2 : end;
                }
                int last = count - 1;
                while (last > Bom && (bytes[last] & 0xc0) == 0x80) --last;
                return Complete(bytes, last, count) == 0 ? last : count;
            }
            int at = Bom, width;
            while (at < count && (width = Complete(bytes, at, count)) != 0) at += width;
            return at;
        }

        // A paged head is a contiguous slice of source, not a projection:
        // preserve CR/LF and stop at the first line/column that cannot fit.
        // Still validate the full decoded sample, including its hidden suffix.
        internal string BoundedHead(char[] chars, int length, byte[] bytes, int count, out int end)
        {
            int shown = length, lines = 1, column = 0;
            for (int i = 0; i < length; ++i)
            {
                char c = chars[i];
                if (c == '\r' || c == '\n')
                {
                    if (lines == PreviewEdit.LineLimit && i < shown) shown = i;
                    if (c == '\r' && i + 1 < length && chars[i + 1] == '\n') ++i;
                    ++lines;
                    column = 0;
                }
                else
                {
                    if (Char.IsControl(c) && c != '\t' || c == '\uFFFE' || c == '\uFFFF')
                    { end = 0; return null; }
                    if (++column > PreviewEdit.ColumnLimit && i < shown)
                        shown = Char.IsLowSurrogate(c) ? i - 1 : i;
                }
            }
            if (shown == length) end = Prefix(bytes, count);
            else
            {
                // Count original encoded characters, not re-encoded bytes:
                // legacy codecs can have multiple representations of a scalar.
                end = Bom;
                for (int i = 0; i < shown; ++i)
                {
                    end += Complete(bytes, end, count);
                    if (Char.IsHighSurrogate(chars[i])) ++i;
                }
            }
            return new string(chars, 0, shown);
        }

        internal long Align(Stream input, long target, Func<bool> current)
        {
            if (target == 0 || target == Size || target == Start || target == End) return target;
            if (target <= Bom) return Bom;
            if (Legacy)
            {
                // A GB lead can also be a trail. Never guess from that byte.
                // Prefer a validated page boundary, or a nearby byte that
                // cannot occur inside either a GBK pair or a GB18030 quad.
                long anchor = End <= target ? End : Start <= target ? Start : Bom;
                anchor = Math.Max(anchor, Bom);
                var bytes = new byte[32 * 1024 + 4];
                long probe = Math.Max(anchor, target - (bytes.Length - 4));
                int length = (int)(target - probe);
                input.Position = probe;
                if (Read(input, bytes, length) != length) throw new IOException();
                for (int i = length - 1; i >= 0; --i)
                    if (bytes[i] < 0x40 && (bytes[i] < '0' || bytes[i] > '9') || bytes[i] == 0x7f)
                    { anchor = probe + i + 1; break; }
                // No synchronizing byte: walk from the known boundary with
                // constant memory and the same cancellation/deadline as reads.
                while (anchor < target)
                {
                    if (!current()) throw new TimeoutException();
                    input.Position = anchor;
                    length = (int)Math.Min(bytes.Length, Size - anchor);
                    if (Read(input, bytes, length) != length) throw new IOException();
                    int at = 0, width;
                    while (anchor + at < target && at < length && (width = Complete(bytes, at, length)) != 0)
                        at += width;
                    if (at == 0) throw new DecoderFallbackException();
                    anchor += at;
                }
                return anchor;
            }
            if (Wide)
            {
                long aligned = target + (target - Bom) % 2;
                if (aligned >= Size) return Size;
                input.Position = aligned;
                int first = input.ReadByte(), second = input.ReadByte();
                int high = Encoding == "utf-16be" ? first : second;
                if (second < 0) throw new DecoderFallbackException();
                return high >= 0xdc && high <= 0xdf ? aligned + 2 : aligned;
            }
            input.Position = target;
            for (int i = 0; i <= 3 && target < Size; ++i, ++target)
            {
                int value = input.ReadByte();
                if (value < 0) throw new IOException();
                if ((value & 0xc0) != 0x80) return target;
            }
            if (target == Size) return target;
            throw new DecoderFallbackException();
        }
    }

    internal void CheckTextChunk(Func<bool> keepWorking)
    {
        var session = textPaging;
        if (session == null || !LiveSession() || !Has("text-chunk.json")) return;
        using (PreviewOverview.PinParents(directory))
        using (PreviewOverview.Pin(directory))
        {
            long revision;
            var command = TakeCommand(Path.Combine(directory, "text-chunk.json"), out revision);
            if (command == null || revision <= session.Revision) return;
            session.Revision = revision;
            var reply = new Dictionary<string, object> { { "revision", revision }, { "status", "invalid" } };
            object action, value;
            long offset = -1;
            bool explicitOffset = command.TryGetValue("offset", out value);
            if (explicitOffset && (value is int || value is long)) offset = Convert.ToInt64(value);
            long start = 0, end = 0;
            bool backward = false;
            string mode = null;
            if (command.Count == (explicitOffset ? 3 : 2) && command.TryGetValue("action", out action) &&
                (!explicitOffset || offset >= 0 && offset <= session.Size))
            {
                switch (action as string)
                {
                    case "head": if (!explicitOffset) mode = "head"; break;
                    case "tail": if (!explicitOffset) { mode = "tail"; backward = true; end = session.Size; } break;
                    case "next": mode = "chunk"; start = explicitOffset ? offset : session.End; break;
                    case "prev": mode = "chunk"; backward = true; end = explicitOffset ? offset : session.Start; break;
                }
            }
            var deadline = Stopwatch.StartNew();
            Func<bool> current = () => keepWorking() && LiveSession() && deadline.ElapsedMilliseconds < 2500;
            if (mode != null && current())
            {
                try
                {
                    string ignored;
                    using (var opened = OpenSnapshot(session.Version, out ignored, reportBusy: true))
                    {
                        var stream = opened is PreviewLinkedFile ? ((PreviewLinkedFile)opened).Stream : (FileStream)opened;
                        if (backward)
                        {
                            end = session.Align(stream, end, current);
                            start = Math.Max(0, end - PreviewEdit.TextLimit);
                        }
                        start = session.Align(stream, start, current);
                        if (!backward) end = mode == "head" ? session.HeadEnd :
                            start + Math.Min(PreviewEdit.TextLimit, session.Size - start);
                        if (start == end) reply["status"] = "end";
                        else
                        {
                            int count = (int)(end - start), bom = start == 0 ? session.Bom : 0;
                            var bytes = new byte[count];
                            stream.Position = start;
                            if (Read(stream, bytes) != count) throw new IOException();
                            int at = bom, width;
                            while (at < count && (width = session.Complete(bytes, at, count)) != 0) at += width;
                            if (end == session.Size && at != count) throw new DecoderFallbackException();
                            string body = session.Codec().GetString(bytes, bom, at - bom);
                            foreach (char c in body)
                                if (Char.IsControl(c) && c != '\t' && c != '\r' && c != '\n' || c == '\uFFFE' || c == '\uFFFF')
                                    throw new DecoderFallbackException();
                            end = start + at;
                            reply["status"] = "ok";
                            reply["body"] = body;
                            reply["encoding"] = session.Encoding;
                            reply["textPaging"] = session.Page(mode, start, end);
                        }
                    }
                }
                catch (DecoderFallbackException) { reply["status"] = "invalid-text"; }
                catch (TimeoutException) { reply["status"] = "timeout"; }
                catch (SnapshotChangedException) { reply["status"] = "changed"; }
                catch (FileNotFoundException) { reply["status"] = "changed"; }
                catch (DirectoryNotFoundException) { reply["status"] = "changed"; }
                catch (IOException ex) { reply["status"] = PreviewEdit.IsSharingViolation(ex) ? "busy" : "unavailable"; }
                catch (UnauthorizedAccessException) { reply["status"] = "unavailable"; }
            }
            if (!keepWorking() || !LiveSession()) return;
            PublishOperation("text-chunk", reply);
            if (Object.Equals(reply["status"], "ok")) { session.Start = start; session.End = end; }
        }
    }

    private void PublishOperation(string operation, object reply)
    {
        string result = Path.Combine(directory, operation + "-result.json"),
            temp = Path.Combine(directory, operation + "-result.tmp");
        File.Delete(temp);
        using (var stream = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
        using (var writer = new StreamWriter(stream, Utf8))
            writer.Write(new JavaScriptSerializer().Serialize(reply));
        if (File.Exists(result)) File.Replace(temp, result, null);
        else File.Move(temp, result);
    }
}
