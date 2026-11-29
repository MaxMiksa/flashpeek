using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Threading;
using System.Web.Script.Serialization;

internal sealed partial class PreviewRequest
{
    private static readonly string[] PlaybackExtensions = "mp3 wav m4a flac ogg aac wma mp4 m4v mov webm mkv".Split(' ');
    private FileStream playbackLease;
    private string playbackAsset;
    private static readonly string[] PdfMarkers = { "pdf-page.json", "pdf-page.tmp", "pdf-page-result.json", "pdf-page-result.tmp",
        "pdf-text", "pdf-text.tmp", "pdf-text-result.txt", "pdf-text-result.tmp" };
    private PdfSession pdf;
    internal bool HasPdf { get { return pdf != null; } }

    private sealed class PdfSession : IDisposable
    {
        internal string Worker;
        internal PreviewEdit.Version Version;
        internal PreviewImages Cache;
        internal bool OwnsCache;
        internal int Count;
        internal long Revision;
        internal bool TextAttempted;
        internal volatile bool TextCancelled;
        internal readonly object TextPublication = new object();
        internal PreviewImages.Lease Previous;

        public void Dispose()
        {
            lock (TextPublication) TextCancelled = true;
            if (Previous != null) Previous.Dispose();
            if (OwnsCache) Cache.Dispose();
        }
    }

    private string PreparePlayback(FileStream source, string worker, string ext, string kind,
        Func<bool> current, Action start, Dictionary<string, object> data, WaitHandle[] cancellation)
    {
        long length = source.Length;
        if (length > MediaWorker.PlaybackByteLimit) return "too-large";
        if (length < 16) return "media-failed";
        if (start != null) start();
        string staged = Path.Combine(directory, "media." + ext);
        string status;
        try
        {
            var clock = Stopwatch.StartNew();
            using (var output = new FileStream(staged, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            {
                var buffer = new byte[256 * 1024];
                for (long left = length; left > 0;)
                {
                    if (!current() || clock.ElapsedMilliseconds >= 1000) return "timeout";
                    int count = (int)Math.Min(left, buffer.Length);
                    if (Read(source, buffer, count) != count) return "media-failed";
                    output.Write(buffer, 0, count);
                    left -= count;
                }
            }
            var input = new FileStream(staged, FileMode.Open, FileAccess.Read, FileShare.Read);
            try
            {
                PreviewEdit.Version stagedVersion;
                if (!PreviewEdit.IsLocalHandle(input, staged, out stagedVersion) || input.Length != length) return "media-failed";
                status = MediaWorker.Probe(worker, staged, ext, kind, current, data, cancellation);
                if (status != null) return status;
                playbackAsset = staged;
                playbackLease = input;
                input = null;
            }
            finally { if (input != null) input.Dispose(); }
            return null;
        }
        finally { if (playbackLease == null) File.Delete(staged); }
    }

    private static void DeletePlayback(string path)
    {
        // Media Foundation can finish releasing its file handle just after the
        // viewer unmounts the player. Don't leave a completed copy for that race.
        for (int attempt = 0; ; ++attempt)
        {
            try { File.Delete(path); return; }
            catch (IOException) { if (attempt == 5) throw; Thread.Sleep(25); }
        }
    }

    private bool LivePdf()
    {
        return Has("ready") && !Has("closed") && !Has("open") && !Has("failed") && !Has("cancelled");
    }

    // Generic host protocol: one in-flight revision, no original path in either
    // direction. Publish the complete page snapshot only after its image exists.
    internal void CheckPdfPage(Func<bool> keepRendering = null, WaitHandle[] cancellation = null)
    {
        if (pdf == null || !LivePdf()) return;
        string path = Path.Combine(directory, "pdf-page.json");
        if (!File.Exists(path))
        {
            CheckPdfText();
            return;
        }
        var serializer = new JavaScriptSerializer { MaxJsonLength = 256, RecursionLimit = 4 };
        Dictionary<string, object> command;
        try
        {
            if (PreviewEdit.IsRedirected(directory) || (File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0) return;
            using (var stream = new FileStream(path, FileMode.Open, FileAccess.Read, FileShare.Read | FileShare.Delete))
            {
                if (stream.Length < 1 || stream.Length > 256) return;
                var bytes = new byte[(int)stream.Length];
                if (Read(stream, bytes) != bytes.Length) return;
                command = serializer.Deserialize<Dictionary<string, object>>(Utf8.GetString(bytes));
            }
        }
        catch (ArgumentException) { return; }
        catch (InvalidOperationException) { return; }
        catch (IOException) { return; }
        finally { if (!PreviewEdit.IsRedirected(directory)) File.Delete(path); }

        object revisionValue, pageValue;
        if (command == null || command.Count != 2 || !command.TryGetValue("revision", out revisionValue) ||
            (!(revisionValue is int) && !(revisionValue is long)) || !command.TryGetValue("page", out pageValue)) return;
        long revision = Convert.ToInt64(revisionValue);
        if (revision <= pdf.Revision || revision > 9007199254740991L) return;
        pdf.Revision = revision;
        int page = pageValue is int ? (int)pageValue : 0;
        var reply = new Dictionary<string, object> { { "revision", revision }, { "status", "invalid" } };
        PreviewImages.Lease next = null;
        try
        {
            if (page > 0 && page <= pdf.Count)
            {
                var rendered = new Dictionary<string, object>();
                string root = Path.GetDirectoryName(directory), temporary = Path.Combine(directory, "media.tmp");
                Func<bool> current = () => LivePdf() && (keepRendering == null || keepRendering());
                try
                {
                    using (OpenPdf(pdf.Version))
                    {
                        var key = new PreviewImages.Key(pdf.Version, "pdf:" + page.ToString(CultureInfo.InvariantCulture));
                        next = pdf.Cache.Find(root, key, rendered);
                        if (next == null)
                        {
                            string kind;
                            if (MediaWorker.Prepare(pdf.Worker, "pdf", Original, temporary, current, rendered,
                                out kind, cancellation: cancellation, page: page) == null && (int)rendered["pageCount"] == pdf.Count)
                            {
                                next = pdf.Cache.Stage(root, kind, null, temporary);
                                pdf.Cache.Remember(root, key, next, rendered);
                            }
                        }
                    }
                }
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
                catch (System.ComponentModel.Win32Exception) { }
                finally { File.Delete(temporary); }
                reply["status"] = next != null ? "ok" : "failed";
                if (next != null)
                {
                    foreach (var field in rendered) reply[field.Key] = field.Value;
                    reply["page"] = page;
                    reply["image"] = next.Name;
                }
            }
            if (!LivePdf()) return;
            string result = Path.Combine(directory, "pdf-page-result.json"), temp = Path.Combine(directory, "pdf-page-result.tmp");
            File.Delete(temp);
            using (var output = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            {
                var bytes = Utf8.GetBytes(serializer.Serialize(reply));
                output.Write(bytes, 0, bytes.Length);
            }
            if (File.Exists(result)) File.Replace(temp, result, null);
            else File.Move(temp, result);
            if (next == null) return;
            if (pdf.Previous != null) pdf.Previous.Dispose();
            pdf.Previous = image;
            image = next;
            next = null;
        }
        finally { if (next != null) next.Dispose(); }
    }

    private FileStream OpenPdf(PreviewEdit.Version expected)
    {
        if (PreviewEdit.IsRedirected(Original)) throw new IOException();
        var source = new FileStream(Original, FileMode.Open, FileAccess.Read, FileShare.Read);
        PreviewEdit.Version version;
        try
        {
            if (PreviewEdit.IsLocalHandle(source, Original, out version) && version.Equals(expected)) return source;
        }
        catch { source.Dispose(); throw; }
        source.Dispose();
        throw new IOException();
    }

    private void CheckPdfText()
    {
        string command = Path.Combine(directory, "pdf-text");
        if (pdf.TextAttempted || !File.Exists(command)) return;
        try
        {
            if (PreviewEdit.IsRedirected(directory) || (File.GetAttributes(command) & FileAttributes.ReparsePoint) != 0 ||
                new FileInfo(command).Length != 0) return;
            pdf.TextAttempted = true;
            File.Delete(command);
            var session = pdf;
            // Pointer-triggered text extraction must not delay turns or new
            // requests. Its bounded worker owns no handle from the host loop.
            ThreadPool.QueueUserWorkItem(_ => ExtractPdfText(session));
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }

    private void ExtractPdfText(PdfSession session)
    {
        string temporary = Path.Combine(directory, "pdf-text-result.tmp");
        string result = Path.Combine(directory, "pdf-text-result.txt");
        try
        {
            if (File.Exists(temporary) || File.Exists(result)) return;
            Func<bool> current = () => !session.TextCancelled && LivePdf();
            bool extracted = false;
            try
            {
                if (current())
                    using (OpenPdf(session.Version)) extracted = MediaWorker.PdfText(session.Worker, Original, temporary, current);
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
            catch (System.ComponentModel.Win32Exception) { }
            catch (InvalidOperationException) { }
            lock (session.TextPublication)
            {
                if (!current() || PreviewEdit.IsRedirected(directory)) return;
                if (!extracted || !File.Exists(temporary))
                {
                    File.Delete(temporary);
                    using (new FileStream(temporary, FileMode.CreateNew, FileAccess.Write, FileShare.None)) { }
                }
                File.Move(temporary, result); // An empty file means no accessible text.
            }
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }
}
