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
    internal const string PdfTextCommand = "pdf-text.json";
    internal const int PdfTextLimit = 16000, PdfTextReplyLimit = 96 * 1024;
    private const int CommandLimit = 256;
    private const long MaxRevision = 9007199254740991L;
    private const string PdfTextScratch = "pdf-text-data.tmp";
    private static readonly string[] PdfMarkers = { "pdf-page.json", "pdf-page.tmp", "pdf-page-result.json", "pdf-page-result.tmp",
        "pdf-part-raster.tmp", "pdf-part-text.tmp", PdfTextCommand, "pdf-text.tmp", "pdf-text-result.json", "pdf-text-result.tmp", PdfTextScratch,
        "pdf-text", "pdf-text-result.txt" }; // Also prune abandoned markers from older releases.
    private PdfSession pdf;
    internal bool HasPdf { get { return pdf != null; } }

    private sealed class PdfSession : IDisposable
    {
        internal string Worker, LinkedPath;
        internal PreviewEdit.Version Version;
        internal PreviewImages Cache;
        internal bool OwnsCache;
        internal int Count;
        internal long Revision, TextRevision;
        internal Thread TextThread;
        internal ManualResetEvent TextStop;
        internal volatile bool TextCancelled;
        internal readonly object TextPublication = new object();
        internal PreviewImages.Lease Previous;
        internal readonly PdfParts Parts = new PdfParts();

        public void Dispose()
        {
            Parts.Dispose();
            lock (TextPublication)
            {
                TextCancelled = true;
                if (TextStop != null) TextStop.Set();
            }
            if (Previous != null) Previous.Dispose();
            if (OwnsCache) Cache.Dispose();
        }

        internal void DrainText()
        {
            Thread worker;
            lock (TextPublication) worker = TextThread;
            if (worker != null) worker.Join();
        }
    }

    private string PreparePlayback(string root, PreviewImages cache, long length, string decoderPath,
        PreviewEdit.Version version, string worker, string ext, string kind, Func<bool> current,
        Dictionary<string, object> data, WaitHandle[] cancellation, bool forceCopy, Action started)
    {
        if (length > MediaWorker.PlaybackByteLimit) return "too-large";
        if (length < 16) return "media-failed";
        string staged = Path.Combine(directory, "media." + ext);
        string poster = Path.Combine(directory, "media.tmp");
        var key = new PreviewImages.Key(version, "poster");
        if (kind == "video" && (image = cache.Find(root, key, data)) != null)
        {
            data["poster"] = true;
            data["image"] = image.Name;
            return null;
        }
        // Keep playback on an independent snapshot. Holding a read lease on a
        // hard link also locks the user's original against writes and replacement.
        bool crossVolume = !String.Equals(Path.GetPathRoot(staged), Path.GetPathRoot(decoderPath), StringComparison.OrdinalIgnoreCase);
        bool split = offerParts && crossVolume && !forceCopy;
        try
        {
            string status;
            int duration;
            try { status = MediaWorker.Probe(worker, decoderPath, ext, kind, current, data, cancellation, out duration,
                poster, split ? null : staged, started, seekCover: split && kind == "video",
                keepCover: split ? (Action<FileStream>)(pin => mediaCoverLease = pin) : null); }
            catch (IOException) { return "media-failed"; }
            catch (System.ComponentModel.Win32Exception) { return "media-failed"; }
            catch (InvalidOperationException) { return "media-failed"; }
            if (status != null) return status;
            if (!current()) return "media-failed";
            if (data.ContainsKey("poster"))
            {
                image = cache.Stage(root, "jpg", null, poster);
                derivativeKey = key;
                data["image"] = image.Name;
                return null;
            }

            if (split && (kind == "audio" || ((Dictionary<string,object>)data["media"]).ContainsKey("cover")))
            {
                OfferPlaybackCopy(data, worker, decoderPath, staged, version, kind == "video" ? duration : 0);
                return null;
            }
            // A playable video without a decodable still keeps its complete legacy surface.
            if (split && (status = MediaWorker.StagePlayback(worker, decoderPath, staged, current, cancellation)) != null)
                return status;

            var input = new FileStream(staged, FileMode.Open, FileAccess.Read, FileShare.Read);
            try
            {
                PreviewEdit.Version stagedVersion;
                if (!PreviewEdit.IsLocalHandle(input, staged, out stagedVersion) || stagedVersion.Links != 1 ||
                    input.Length != length) return "media-failed";
                playbackAsset = staged;
                playbackLease = input;
                input = null;
                if (kind == "video")
                {
                    videoFrame = new VideoFrameSession { Worker = worker, Duration = duration };
                    data["videoFrame"] = true;
                }
            }
            finally { if (input != null) input.Dispose(); }
            return null;
        }
        catch (IOException) { return "media-failed"; }
        catch (UnauthorizedAccessException) { return "media-failed"; }
        finally
        {
            if (playbackLease == null && mediaParts == null)
            {
                data.Remove("media");
                // A worker can finish writing a cover/copy just before it fails
                // or is killed. Do not keep unvalidated bytes for a notice's lifetime.
                if (mediaCoverLease != null) { mediaCoverLease.Dispose(); mediaCoverLease = null; }
                string cover = Path.Combine(directory, "media-cover.jpg");
                if (File.Exists(staged) || File.Exists(poster) || File.Exists(cover))
                {
                    playbackAsset = staged; // Dispose retries if a transient lock prevents deletion.
                    try
                    {
                        using (PreviewOverview.PinParents(directory))
                        using (PreviewOverview.Pin(directory))
                        {
                            File.Delete(staged);
                            File.Delete(poster);
                            File.Delete(cover);
                        }
                    }
                    catch (IOException) { }
                    catch (UnauthorizedAccessException) { }
                }
            }
        }
    }

    private bool LiveSession()
    {
        return Has("ready") && !Has("closed") && !Has("open") && !Has("locate") && !Has("failed") && !Has("cancelled");
    }

    // Generic host protocol: one in-flight revision, no original path in either
    // direction. Publish the complete page snapshot only after its image exists.
    internal void CheckPdfPage(Func<bool> keepRendering = null, WaitHandle[] cancellation = null)
    {
        if (pdf == null || !LiveSession()) return;
        string path = Path.Combine(directory, "pdf-page.json");
        if (!File.Exists(path))
        {
            CheckPdfText();
            return;
        }
        long revision;
        var command = TakeCommand(path, out revision);
        object pageValue;
        if (command == null || command.Count != 2 || revision <= pdf.Revision ||
            !command.TryGetValue("page", out pageValue)) return;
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
                Func<bool> current = () => LiveSession() && (keepRendering == null || keepRendering());
                try
                {
                    string decoderPath;
                    using (OpenPdf(pdf, out decoderPath))
                    {
                        var key = new PreviewImages.Key(pdf.Version, "pdf:" + page.ToString(CultureInfo.InvariantCulture));
                        next = pdf.Cache.Find(root, key, rendered);
                        if (next == null)
                        {
                            string kind;
                            if (MediaWorker.Prepare(pdf.Worker, "pdf", decoderPath, temporary, current, rendered,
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
            if (!LiveSession()) return;
            string result = Path.Combine(directory, "pdf-page-result.json"), temp = Path.Combine(directory, "pdf-page-result.tmp");
            File.Delete(temp);
            using (var output = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            {
                var bytes = Utf8.GetBytes(new JavaScriptSerializer().Serialize(reply));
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

    private IDisposable OpenPdf(PdfSession session, out string decoderPath)
    {
        return OpenSnapshot(session.Version, session.LinkedPath, out decoderPath);
    }

    private IDisposable OpenSnapshot(PreviewEdit.Version expected, string linkedPath, out string decoderPath)
    {
        if (linkedPath != null)
        {
            var linked = PreviewLinkedFile.TryOpen(Original);
            if (linked != null)
            {
                if (String.Equals(linked.ResolvedPath, linkedPath, StringComparison.OrdinalIgnoreCase) &&
                    linked.Version.Equals(expected))
                {
                    decoderPath = linked.ResolvedPath;
                    return linked;
                }
                linked.Dispose();
            }
            throw new IOException();
        }

        decoderPath = Original;
        if (PreviewEdit.IsRedirected(Original)) throw new IOException();
        var source = PreviewLinkedFile.OpenLocal(Original, FileAccess.Read, FileShare.Read);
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
        var session = pdf;
        string command = Path.Combine(directory, PdfTextCommand);
        if (session.Worker == null || !File.Exists(command)) return;
        lock (session.TextPublication)
        {
            if (session.TextThread != null || session.TextCancelled) return;
            long revision;
            var data = TakeCommand(command, out revision);
            if (data == null || revision <= session.TextRevision) return;
            session.TextRevision = revision;
            object value;
            int page = data.Count == 1 ? 0 : data.Count == 2 && data.TryGetValue("page", out value) &&
                value is int && (int)value > 0 && (int)value <= session.Count ? (int)value : -1;
            // A single background extraction per session; leave any newer
            // command pending until this revision has finished publishing.
            var stop = new ManualResetEvent(false);
            session.TextStop = stop;
            session.TextThread = new Thread(() => ExtractPdfText(session, revision, page, stop)) { IsBackground = true };
            session.TextThread.Start();
        }
    }

    private Dictionary<string, object> TakeCommand(string command, out long revision, int byteLimit = CommandLimit)
    {
        revision = 0;
        Dictionary<string, object> data = null;
        try
        {
            if (PreviewEdit.IsRedirected(directory)) return null;
            if ((File.GetAttributes(command) & (FileAttributes.ReparsePoint | Cloud | NonFile)) == 0)
                using (var input = PreviewLinkedFile.OpenLocal(command, FileAccess.Read, FileShare.Read))
                {
                    PreviewEdit.Version snapshot;
                    if (PreviewEdit.IsLocalHandle(input, command, out snapshot) && input.Length >= 1 && input.Length <= byteLimit)
                    {
                        var bytes = new byte[(int)input.Length];
                        if (Read(input, bytes) == bytes.Length)
                            data = new JavaScriptSerializer { MaxJsonLength = byteLimit, RecursionLimit = 4 }
                                .Deserialize<Dictionary<string, object>>(Utf8.GetString(bytes));
                    }
                }
        }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
        catch (ArgumentException) { }
        catch (InvalidOperationException) { }
        try { File.Delete(command); }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
        object value;
        if (data == null || !data.TryGetValue("revision", out value) || (!(value is int) && !(value is long))) return null;
        revision = Convert.ToInt64(value);
        return revision >= 1 && revision <= MaxRevision ? data : null;
    }

    private void ExtractPdfText(PdfSession session, long revision, int page, ManualResetEvent stop)
    {
        string scratch = Path.Combine(directory, PdfTextScratch);
        Func<bool> current = () => !session.TextCancelled && LiveSession();
        string status = page >= 0 ? "failed" : "invalid", body = null;
        IDisposable source = null;
        string temporary = Path.Combine(directory, "pdf-text-result.tmp"), result = Path.Combine(directory, "pdf-text-result.json");
        try
        {
            if (page >= 0 && current() && !PreviewEdit.IsRedirected(directory))
            {
                string decoderPath;
                source = OpenPdf(session, out decoderPath);
                status = MediaWorker.PdfText(session.Worker, decoderPath, scratch, current, stop, page);
                if (status == "ok" || status == "truncated") body = ReadPdfText(scratch);
                else if (status != "empty" && status != "timeout") status = "failed";
            }
        }
        catch (IOException) { status = "failed"; }
        catch (UnauthorizedAccessException) { status = "failed"; }
        catch (System.ComponentModel.Win32Exception) { status = "failed"; }
        catch (ArgumentException) { status = "failed"; }
        catch (InvalidOperationException) { status = "failed"; }
        if (body == null && (status == "ok" || status == "truncated")) status = "failed";
        lock (session.TextPublication)
        {
            try
            {
                if (!current() || PreviewEdit.IsRedirected(directory)) return;
                var reply = new Dictionary<string, object> { { "revision", revision }, { "status", status } };
                if (page > 0) reply["page"] = page;
                if (body != null) reply["text"] = body;
                var bytes = Utf8.GetBytes(new JavaScriptSerializer().Serialize(reply));
                if (bytes.Length > PdfTextReplyLimit) return;
                File.Delete(temporary);
                using (var output = new FileStream(temporary, FileMode.CreateNew, FileAccess.Write, FileShare.None))
                    output.Write(bytes, 0, bytes.Length);
                if (File.Exists(result)) File.Replace(temporary, result, null);
                else File.Move(temporary, result);
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
            finally
            {
                if (source != null) source.Dispose();
                // On close, Dispose drains this worker before removing its files under the directory lease.
                if (!session.TextCancelled)
                {
                    try
                    {
                        if (!PreviewEdit.IsRedirected(directory))
                        {
                            File.Delete(scratch);
                            File.Delete(temporary);
                        }
                    }
                    catch (IOException) { }
                    catch (UnauthorizedAccessException) { }
                }
                session.TextStop = null;
                session.TextThread = null;
                stop.Dispose();
            }
        }
    }

    private static string ReadPdfText(string path)
    {
        if ((File.GetAttributes(path) & FileAttributes.ReparsePoint) != 0) return null;
        using (var input = File.OpenRead(path))
        {
            if (input.Length < 1 || input.Length > PdfTextLimit * 3) return null;
            var bytes = new byte[(int)input.Length];
            if (Read(input, bytes) != bytes.Length) return null;
            string text = Utf8.GetString(bytes);
            return text.Length <= PdfTextLimit && !String.IsNullOrWhiteSpace(text) ? text : null;
        }
    }
}
