using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Text;
using System.Threading;
using System.Threading.Tasks;
using System.Web.Script.Serialization;

internal sealed partial class PreviewRequest
{
    // The caller owns (session, generation, operation, revision), envelopes and publication.
    // No path, file name, render scale or worker argument comes from a part command.
    internal Dictionary<string, object> RequestPdfPart(string operation, int index, Func<bool> current)
    {
        var session = pdf;
        if (session == null || session.Worker == null || index < 1 || index > session.Count ||
            (operation != "pdf-page" && operation != "pdf-thumbnail" && operation != "pdf-text"))
            return PdfPartStatus("invalid");
        try
        {
            if (current == null || !current() || !LiveSession()) return PdfPartStatus("failed");
            using (PreviewOverview.PinParents(directory))
            using (PreviewOverview.Pin(directory))
            {
                string decoderPath;
                using (OpenPdf(session, out decoderPath))
                {
                    Func<bool> valid = () => current() && LiveSession();
                    return session.Parts.Request(session.Worker, decoderPath, directory, session.Count, operation, index, valid);
                }
            }
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        catch (InvalidOperationException) { }
        catch (System.ComponentModel.Win32Exception) { }
        catch (ArgumentException) { }
        return PdfPartStatus("failed");
    }

    internal void CancelPdfPart(string operation)
    {
        var session = pdf;
        if (session != null) session.Parts.Cancel(operation);
    }

    private List<PreviewImages.Lease> DetachPdfThumbnails(int[] pages)
    {
        var session = pdf;
        if (session == null || pages == null || pages.Length > 16 ||
            Array.Exists(pages, p => p < 1 || p > session.Count)) return null;
        return session.Parts.DetachThumbnails(pages);
    }

    private static Dictionary<string, object> PdfPartStatus(string status)
    { return new Dictionary<string, object> { { "status", status } }; }

    private sealed class PdfParts : IDisposable
    {
        private readonly object raster = new object(), text = new object();
        private volatile bool closed;
        private int bodyRevision, thumbRevision, textRevision, foreground;
        // Only touched under raster. This cache is not shared with v1, other requests or hosts.
        private PreviewImages assets;
        private readonly Queue<PreviewImages.Lease> bodies = new Queue<PreviewImages.Lease>();
        private readonly Dictionary<int, PreviewImages.Lease> thumbs = new Dictionary<int, PreviewImages.Lease>();
        private readonly object assetGate = new object();
        private int renderingThumb;
        private int[] retained;
        private Process helper;
        private int helperCalls;
        private Stopwatch lifetime;
        private Timer idle;
        private long idleDue;

        internal void Cancel(string op)
        {
            if (op == "pdf-text") { Interlocked.Increment(ref textRevision); return; }
            if (op == "pdf-page") { Interlocked.Increment(ref bodyRevision); return; }
            if (op == "pdf-thumbnail") Interlocked.Increment(ref thumbRevision);
        }

        internal List<PreviewImages.Lease> DetachThumbnails(int[] pages)
        {
            lock (assetGate)
            {
                if (closed) return null;
                retained = pages;
                if (renderingThumb != 0 && Array.IndexOf(retained, renderingThumb) < 0)
                    Interlocked.Increment(ref thumbRevision);
                List<PreviewImages.Lease> retired = null;
                if (thumbs.Count == 0) return retired;
                foreach (int page in new List<int>(thumbs.Keys))
                    if (Array.IndexOf(retained, page) < 0)
                    {
                        if (retired == null) retired = new List<PreviewImages.Lease>();
                        retired.Add(thumbs[page]);
                        thumbs.Remove(page);
                    }
                return retired;
            }
        }

        internal Dictionary<string, object> Request(string worker, string source, string directory, int count,
            string op, int page, Func<bool> valid)
        {
            if (op == "pdf-text")
            {
                int epoch = Interlocked.Increment(ref textRevision);
                Func<bool> active = () => !closed && epoch == Volatile.Read(ref textRevision) && valid();
                lock (text)
                {
                    if (!active()) return PdfPartStatus("failed");
                    string path = Path.Combine(directory, "pdf-part-text.tmp");
                    try
                    {
                        string status = MediaWorker.PdfText(worker, source, path, active, null, page);
                        if (!active()) return PdfPartStatus("failed");
                        if (status != "ok" && status != "truncated")
                            return PdfPartStatus(status == "timeout" || status == "empty" ? status : "failed");
                        string content = ReadPdfText(path);
                        if (content == null) return PdfPartStatus("failed");
                        var reply = PdfPartStatus(status);
                        reply["text"] = content;
                        return reply;
                    }
                    finally { File.Delete(path); }
                }
            }

            bool body = op == "pdf-page";
            if (body) Interlocked.Increment(ref foreground);
            try
            {
                int epoch = body ? Interlocked.Increment(ref bodyRevision) : Volatile.Read(ref thumbRevision);
                // A newer body invalidates even already-queued thumbnails. Don't
                // wait on the raster lock before announcing foreground demand.
                int bodyAtAdmission = Volatile.Read(ref bodyRevision);
                Func<bool> wanted = () => !closed && (body ? epoch == Volatile.Read(ref bodyRevision) :
                    Volatile.Read(ref foreground) == 0 && bodyAtAdmission == Volatile.Read(ref bodyRevision) &&
                    epoch == Volatile.Read(ref thumbRevision));
                Func<bool> active = () => wanted() && valid();
                if (!active()) return PdfPartStatus("failed");
                lock (raster)
                {
                    if (!active()) return PdfPartStatus("failed");
                    string path = Path.Combine(directory, "pdf-part-raster.tmp");
                    try
                    {
                        if (!body) lock (assetGate)
                        {
                            // Don't evict arbitrary files a viewer still leases.
                            if ((retained != null && Array.IndexOf(retained, page) < 0) ||
                                (thumbs.Count >= 16 && !thumbs.ContainsKey(page))) return PdfPartStatus("failed");
                            renderingThumb = page;
                        }
                        var meta = Render(worker, source, path, page, body, active);
                        if (meta == null || !active()) return PdfPartStatus("failed");
                        var reply = PdfPartStatus("ok");
                        string format = "png";
                        if (MediaWorker.ValidateImage(meta, "pdf", path, active, reply, ref format, page, 0, false) != null ||
                            (int)reply["pageCount"] != count || (!body && ((int)reply["imageWidth"] > 176 ||
                            (int)reply["imageHeight"] > 208)) || !active()) return PdfPartStatus("failed");
                        // Staging/rehashing must not hold the lease-table lock:
                        // the host takes it while claiming release commands.
                        if (assets == null) assets = new PreviewImages(false, deferReclamation: true);
                        var asset = assets.Stage(Path.GetDirectoryName(directory), format, null, path);
                        var retired = asset;
                        try
                        {
                            if (!active()) return PdfPartStatus("failed");
                            lock (assetGate)
                            {
                                if (!wanted()) return PdfPartStatus("failed");
                                if (body)
                                {
                                    bodies.Enqueue(asset);
                                    retired = bodies.Count > 2 ? bodies.Dequeue() : null;
                                }
                                else
                                {
                                    thumbs.TryGetValue(page, out retired);
                                    thumbs[page] = asset;
                                }
                            }
                        }
                        finally { if (retired != null) retired.Dispose(); }
                        reply["page"] = page;
                        reply["image"] = asset.Name;
                        return reply;
                    }
                    finally
                    {
                        if (!body) lock (assetGate) renderingThumb = 0;
                        File.Delete(path);
                    }
                }
            }
            finally { if (body) Interlocked.Decrement(ref foreground); }
        }

        private Dictionary<string, object> Render(string worker, string source, string path,
            int page, bool body, Func<bool> active)
        {
            var deadline = Stopwatch.StartNew();
            // Cumulative native read/operation budgets are intentionally NOT reset
            // on a shared document. A reused helper may exhaust its stream budget
            // on this page; permit one cold attempt within the original deadline.
            if (helper != null && (helper.HasExited || lifetime.ElapsedMilliseconds > 2900 || helperCalls >= 63))
                StopHelper();
            bool wasWarm = helper != null;
            var result = AttemptRender(worker,source,path,page,body,active,deadline);
            if (result == null && wasWarm && active() && deadline.ElapsedMilliseconds < 1800 && !File.Exists(path))
                result = AttemptRender(worker,source,path,page,body,active,deadline);
            return result;
        }

        private Dictionary<string, object> AttemptRender(string worker, string source, string path,
            int page, bool body, Func<bool> active, Stopwatch deadline)
        {
            // The native watchdog remains 5 s for the entire lease, with the same job limits as v1.
            if (helper == null)
            {
                helper = Process.Start(new ProcessStartInfo(worker, "pdf-lease \"" + source + "\" \"" + path + "\"")
                {
                    UseShellExecute = false, CreateNoWindow = true, RedirectStandardInput = true,
                    RedirectStandardOutput = true, WorkingDirectory = Path.GetDirectoryName(worker)
                });
                if (helper == null) return null;
                lifetime = Stopwatch.StartNew();
                helperCalls = 0;
            }
            bool reusable = false;
            try
            {
                helperCalls++;
                // Write ASCII commands directly. The worker handles a one-time UTF-8
                // preamble that .NET Framework can emit during Process.Start.
                var command = Encoding.ASCII.GetBytes((body ? "P" : "T") + page.ToString(CultureInfo.InvariantCulture) + "\n");
                var pipe = helper.StandardInput.BaseStream;
                pipe.Write(command, 0, command.Length);
                pipe.Flush();
                Task<string> read = helper.StandardOutput.ReadLineAsync();
                while (!read.IsCompleted)
                {
                    if (!active() || deadline.ElapsedMilliseconds >= 1800) return null;
                    try { read.Wait(8); }
                    catch (AggregateException) { return null; }
                }
                var line = read.GetAwaiter().GetResult();
                if (line == null || line.Length > 512 || !active()) return null;
                var metadata = new JavaScriptSerializer { MaxJsonLength = 512, RecursionLimit = 2 }
                    .Deserialize<Dictionary<string, object>>(line);
                reusable = true;
                // Give a short burst of visible tiles/page turns one device and
                // document. Retire both even if the view then remains idle.
                idleDue = Stopwatch.GetTimestamp() + Stopwatch.Frequency / 2;
                if (idle == null) idle = new Timer(Idle, null, 500, Timeout.Infinite);
                else idle.Change(500, Timeout.Infinite);
                return metadata;
            }
            catch (IOException) { return null; } // A retiring lease can close its pipe.
            finally { if (!reusable) StopHelper(); }
        }

        private void Idle(object unused)
        {
            lock (raster)
            {
                if (closed || helper == null) return;
                long left = idleDue - Stopwatch.GetTimestamp();
                if (left > 0) idle.Change((int)(left * 1000 / Stopwatch.Frequency) + 1, Timeout.Infinite);
                else StopHelper();
            }
        }

        private void StopHelper()
        {
            if (helper == null) return;
            try
            {
                if (!helper.HasExited)
                {
                    try { helper.Kill(); } catch (InvalidOperationException) { }
                    helper.WaitForExit();
                }
            }
            finally
            {
                helper.StandardInput.BaseStream.Dispose();
                helper.StandardOutput.Dispose();
                helper.Dispose();
                helper = null;
            }
        }

        public void Dispose()
        {
            closed = true;
            PreviewImages cache;
            List<PreviewImages.Lease> retired;
            lock (raster)
            {
                if (idle != null) { idle.Dispose(); idle = null; }
                StopHelper();
                lock (assetGate)
                {
                    retired = new List<PreviewImages.Lease>(thumbs.Values);
                    while (bodies.Count > 0) retired.Add(bodies.Dequeue());
                    thumbs.Clear();
                    cache = assets;
                    assets = null;
                }
            }
            foreach (var lease in retired) lease.Dispose();
            if (cache != null) cache.Dispose();
            lock (text) { } // All text staging is gone before the directory lease is retired.
        }
    }
}
