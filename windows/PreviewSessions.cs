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
        internal string Worker;
        internal PreviewEdit.Version Version;
        internal long Change;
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

    private const long StreamVideoThreshold = 256 * 1024;

    private string PreparePlayback(string root, PreviewImages cache, FileStream source, string decoderPath,
        PreviewEdit.Version version, string worker, string ext, string kind, Func<bool> current,
        Dictionary<string, object> data, WaitHandle[] cancellation, bool forceCopy, Action started)
    {
        long length = version.Length;
        if (length > MediaWorker.PlaybackByteLimit) return "too-large";
        if (length < 16) return "media-failed";
        string staged = Path.Combine(directory, "media." + ext);
        string poster = Path.Combine(directory, "media.tmp");
        bool video = kind == "video";
        long change = video ? PreviewImages.ChangeTime(source) : 0;
        bool crossVolume = !String.Equals(Path.GetPathRoot(staged), Path.GetPathRoot(decoderPath), StringComparison.OrdinalIgnoreCase);
        bool preferStream = offerParts && !forceCopy && (crossVolume || length >= StreamVideoThreshold);
        var key = new PreviewImages.Key(version, preferStream ? "video:cover" : "video", Original, change);
        var probe = new Dictionary<string, object>();
        bool hit = change != 0 && cache.TryFind(root, key, probe, out derivativeAsset);
        var diskKey = !hit && !forceCopy ? PreviewImages.Identify(source, version, change, Original,
            "video", preferStream ? "probe/seek-cover/jpg" : "probe/stage-cover/jpg", extension: ext) : null;
        if (!hit && cache.TryDisk(root, directory, diskKey, probe, current, true, out derivativeAsset, out mediaCoverLease))
        {
            hit = true;
            // The cover already belongs to this request, not to a shared
            // raster lease. Do not retain a probe that advertises a cover
            // without also retaining the corresponding bytes.
            if (mediaCoverLease == null)
            {
                derivativeKey = key;
                derivativeData = probe;
            }
        }
        FileStream streaming = null;
        try
        {
            if (hit && !probe.ContainsKey("media"))
            {
                image = derivativeAsset;
                derivativeAsset = null;
                PublishPoster(data, probe);
                return null;
            }

            if (preferStream && change != 0) streaming = TryOpenStreamSource(decoderPath, version, change);
            // Preserve the existing negotiated cross-volume lane for audio.
            bool originalSplit = !video && offerParts && crossVolume && !forceCopy;
            bool split = streaming != null || originalSplit;
            int duration;
            Dictionary<string, object> media;
            if (!hit)
            {
                string status = MediaWorker.Probe(worker, decoderPath, ext, kind, current, probe, cancellation, out duration,
                    poster, split ? null : staged, started, seekCover: split && video, sourceLength: length);
                if (status != null || !current()) return status ?? "media-failed";
                if (probe.ContainsKey("poster"))
                {
                    image = cache.Stage(root, "jpg", null, poster);
                    if (change != 0) { derivativeKey = key; derivativeData = probe; diskDerivative = diskKey; }
                    PublishPoster(data, probe);
                    return null;
                }

                media = (Dictionary<string, object>)probe["media"];
                if (media.ContainsKey("cover"))
                {
                    derivativeAsset = cache.Stage(root, "jpg", null, poster);
                }
                // A working stream does not require a cover. Cache the probe
                // even when the decoder could not produce a still image.
                if (change != 0 && (split || !preferStream))
                {
                    derivativeKey = key;
                    derivativeData = probe;
                    diskDerivative = diskKey;
                }
            }
            else
            {
                media = (Dictionary<string, object>)probe["media"];
                duration = (int)media["durationMs"];
                if (!split)
                {
                    if (started != null) started();
                    CopyPlayback(source, staged, current);
                }
            }

            data["media"] = new Dictionary<string, object>(media);
            if (derivativeAsset != null) StagePlaybackCover(root, derivativeAsset);
            if (streaming != null)
            {
                OfferDeleteSharedPlayback(data, worker, decoderPath, ext, version, change, duration, streaming);
                streaming = null; // The stream session now owns the handle.
                return null;
            }
            if (originalSplit)
            {
                OfferPlaybackStream(data, worker, decoderPath, ext, version, video ? duration : 0);
                return null;
            }

            var input = new FileStream(staged, FileMode.Open, FileAccess.Read, FileShare.Read);
            try
            {
                PreviewEdit.Version stagedVersion;
                if (!PreviewEdit.IsLocalHandle(input, staged, out stagedVersion) || stagedVersion.Links != 1 ||
                    stagedVersion.Length != length) return "media-failed";
                playbackAsset = staged;
                playbackLease = input;
                input = null;
                if (kind == "video")
                {
                    videoFrame = CreateVideoFrameSession(worker, staged, duration, data);
                    data["videoFrame"] = true;
                }
            }
            finally { if (input != null) input.Dispose(); }
            return null;
        }
        catch (IOException) { return "media-failed"; }
        catch (UnauthorizedAccessException) { return "media-failed"; }
        catch (System.ComponentModel.Win32Exception) { return "media-failed"; }
        catch (InvalidOperationException) { return "media-failed"; }
        finally
        {
            if (streaming != null) streaming.Dispose();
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

    private void PublishPoster(Dictionary<string, object> data, Dictionary<string, object> probe)
    {
        foreach (var field in probe) data[field.Key] = field.Value;
        data["poster"] = true;
        data["image"] = image.Name;
    }

    private void StagePlaybackCover(string root, PreviewImages.Lease cover)
    {
        string target = Path.Combine(directory, "media-cover.jpg");
        using (PreviewOverview.PinParents(directory))
        using (PreviewOverview.Pin(directory))
        {
            File.Copy(Path.Combine(root, cover.Name), target);
            var pin = PreviewLinkedFile.OpenLocal(target, FileAccess.Read, FileShare.Read);
            try
            {
                PreviewEdit.Version version;
                if (!PreviewEdit.IsLocalHandle(pin, target, out version) || version.Links != 1 || version.Length != cover.Bytes)
                    throw new IOException("Invalid playback cover.");
                mediaCoverLease = pin;
            }
            finally { if (mediaCoverLease != pin) pin.Dispose(); }
        }
    }

    private void CopyPlayback(FileStream source, string path, Func<bool> current)
    {
        using (PreviewOverview.PinParents(directory))
        using (PreviewOverview.Pin(directory))
        using (var output = new FileStream(path, FileMode.CreateNew, FileAccess.Write, FileShare.None))
        {
            byte[] buffer = new byte[64 * 1024];
            int count;
            while (current() && (count = source.Read(buffer, 0, buffer.Length)) != 0)
                output.Write(buffer, 0, count);
            if (!current() || output.Length != source.Length) throw new IOException("Incomplete media snapshot.");
        }
    }

    private static FileStream TryOpenStreamSource(string path, PreviewEdit.Version expected, long change)
    {
        FileStream input = null;
        try
        {
            input = PreviewLinkedFile.OpenLocal(path, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete);
            PreviewEdit.Version actual;
            if (!PreviewEdit.IsLocalHandle(input, path, out actual) || !actual.Equals(expected) ||
                PreviewImages.ChangeTime(input) != change) return null;
            PreviewMediaStream.BindVersion(input, change);
            var verified = input;
            input = null;
            return verified;
        }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
        finally { if (input != null) input.Dispose(); }
    }

    private void OfferDeleteSharedPlayback(Dictionary<string, object> data, string worker, string source,
        string ext, PreviewEdit.Version version, long change, int duration, FileStream input)
    {
        // HTTP borrows the verified handle. The optional frame worker must
        // open by name, so bind its open to the exact same file generation.
        string frameSource = source + ":flashpeek-frame-" + String.Format(CultureInfo.InvariantCulture,
            "{0:x8}{1:x8}{2:x8}{3:x8}{4:x8}{5:x8}{6:x8}{7:x8}{8:x8}{9:x16}.{10}",
            version.Volume, version.IndexHigh, version.IndexLow, version.CreatedHigh, version.CreatedLow,
            version.WriteHigh, version.WriteLow, version.SizeHigh, version.SizeLow, change, ext);
        var stream = new PlaybackStream { Extension = ext, Snapshot = input, Input = input,
            Frame = CreateVideoFrameSession(worker, frameSource, duration, data) };
        data["playbackPending"] = true;
        data["videoFrame"] = true;
        ((Dictionary<string, object>)data["media"]).Remove("asset");
        OfferSessionParts(data, "media", MediaOperations);
        mediaParts = stream;
    }

    private bool LiveSession()
    {
        return !retiring && Has("ready") && !Has("closed") && !Has("open") && !Has("locate") && !Has("failed") && !Has("cancelled");
    }

    private PreviewImages.DiskKey PdfDiskKey(FileStream source, PreviewEdit.Version version, long change, int page)
    {
        return PreviewImages.Identify(source, version, change, Original, "pdf",
            "page/full-warp/2048-3mp/png-or-jpg", page);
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
        PreviewImages.DiskKey persist = null;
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
                    using (PreviewOverview.PinParents(directory))
                    using (PreviewOverview.Pin(directory))
                    using (var opened = OpenPdf(pdf, out decoderPath))
                    {
                        var source = PdfSource(opened);
                        long change = PreviewImages.ChangeTime(source);
                        var key = new PreviewImages.Key(pdf.Version, "pdf:" + page.ToString(CultureInfo.InvariantCulture),
                            Original, change);
                        if (change != 0) next = pdf.Cache.Find(root, key, rendered);
                        var diskKey = next == null ? PdfDiskKey(source, pdf.Version, change, page) : null;
                        Func<bool> active = () => current() && (cancellation == null ||
                            !Array.Exists(cancellation, signal => signal.WaitOne(0)));
                        if (next == null && pdf.Cache.TryDisk(root, directory, diskKey, rendered, active, out next))
                        {
                            if ((int)rendered["pageCount"] != pdf.Count)
                            {
                                next.Dispose();
                                next = null;
                                rendered.Clear();
                            }
                            else pdf.Cache.Remember(root, key, next, rendered);
                        }
                        if (next == null && pdf.Worker != null && active())
                        {
                            var frame = pdf.Parts.Request(pdf.Worker, decoderPath, directory, pdf.Count, "pdf-page", page, active);
                            if (Object.Equals(frame["status"], "ok") && active())
                            {
                                string name = (string)frame["image"];
                                string kind = Path.GetExtension(name).Substring(1);
                                File.Copy(Path.Combine(root, name), temporary);
                                next = pdf.Cache.Stage(root, kind, null, temporary);
                                foreach (var field in frame)
                                    if (field.Key != "status" && field.Key != "image" && field.Key != "page")
                                        rendered[field.Key] = field.Value;
                                persist = diskKey;
                                if (change != 0) pdf.Cache.Remember(root, key, next, rendered);
                            }
                        }
                    }
                }
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
                catch (System.ComponentModel.Win32Exception) { }
                catch (InvalidOperationException) { }
                catch (ArgumentException) { }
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
            pdf.Cache.PersistAfterPublish(Path.GetDirectoryName(directory), persist, next, reply);
            if (pdf.Previous != null) pdf.Previous.Dispose();
            pdf.Previous = image;
            image = next;
            next = null;
        }
        finally { if (next != null) next.Dispose(); }
    }

    private IDisposable OpenPdf(PdfSession session, out string decoderPath)
    {
        var source = OpenSnapshot(session.Version, out decoderPath);
        if (session.Change == 0 || PreviewImages.ChangeTime(PdfSource(source)) == session.Change) return source;
        source.Dispose();
        throw new SnapshotChangedException();
    }

    private static FileStream PdfSource(IDisposable source)
    {
        var linked = source as PreviewLinkedFile;
        return linked == null ? (FileStream)source : linked.Stream;
    }

    private sealed class SnapshotChangedException : IOException { }

    private IDisposable OpenSnapshot(PreviewEdit.Version expected, out string decoderPath, bool reportBusy = false)
    {
        if (linkedSource != null)
        {
            var linked = PreviewLinkedFile.TryOpen(Original, linkedSource, reportBusy: reportBusy);
            if (linked != null)
            {
                if (linked.Version.Equals(expected))
                {
                    decoderPath = linked.ResolvedPath;
                    return linked;
                }
                linked.Dispose();
            }
            throw new SnapshotChangedException();
        }

        decoderPath = Original;
        if (PreviewEdit.IsRedirected(Original)) throw new SnapshotChangedException();
        var source = PreviewLinkedFile.OpenLocal(Original, FileAccess.Read, FileShare.Read);
        PreviewEdit.Version version;
        try
        {
            if (PreviewEdit.IsLocalHandle(source, Original, out version) && version.Equals(expected)) return source;
        }
        catch { source.Dispose(); throw; }
        source.Dispose();
        throw new SnapshotChangedException();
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
