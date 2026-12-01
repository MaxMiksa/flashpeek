using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using System.Web.Script.Serialization;
using Microsoft.Win32.SafeHandles;

internal static class MediaWorker
{
#if PREVIEW_LIFECYCLE_AUDIT
    // Compiled only into the isolated lifecycle regression driver.
    internal static Action<int, bool, bool, int> ObserveExit;
#endif
    internal const int SourceByteLimit = 32 * 1024 * 1024;
    internal const int PlaybackByteLimit = 128 * 1024 * 1024;

    internal static string PlaybackKind(string ext)
    {
        switch (ext)
        {
            case "mp3": case "wav": case "m4a": case "flac": case "ogg": case "aac": case "wma": return "audio";
            case "mp4": case "m4v": case "mov": case "webm": case "mkv": return "video";
            default: return null;
        }
    }

    internal static string Mode(string ext)
    {
        switch (ext)
        {
            case "jpg": case "jpeg": return "jpeg";
            case "tif": case "tiff": return "tiff";
            case "mp4": case "m4v": case "mov": case "mkv": case "webm": return "poster";
            case "cr2": case "cr3": case "nef": case "arw": case "dng": case "raf": case "orf": case "rw2": return "raw";
            case "ttf": case "otf": return "font";
            case "png": case "webp": case "bmp": case "gif": case "ico": case "pdf":
            case "heic": case "heif": case "avif": return ext;
            default: return null;
        }
    }

    internal static string OutputKind(string mode)
    { return mode == "jpeg" || mode == "poster" || mode == "raw" || mode == "video-frame" ? "jpg" : "png"; }

    internal static bool WithinSourcePixels(string mode, uint width, uint height)
    {
        bool wide = mode == "jpeg" || mode == "pdf" || mode == "raw";
        uint side = wide ? 12000u : 8192u;
        return width <= side && height <= side && width * height <= (wide ? 50000000u : 12000000u);
    }

    internal static string Failure(string mode)
    {
        return mode == "poster" || mode == "video-frame" ? "media-failed" : mode == "pdf" ? "invalid-pdf" :
            mode == "raw" ? "raw-preview-unavailable" : mode == "font" ? "font-preview-unavailable" : "invalid-image";
    }

    // Null denotes success; otherwise return a short status code without any path or decoder text.
    internal static string Prepare(string worker, string mode, string source, string output,
        Func<bool> current, Dictionary<string, object> data, out string kind,
        Action started = null, WaitHandle[] cancellation = null, int page = 1, int positionMs = 0, bool copy = false)
    {
        kind = OutputKind(mode);
        string failed = Failure(mode);
        Dictionary<string, object> result;
        string status = Run(worker, mode + " \"" + source + "\" \"" + output + "\"" +
            (mode == "pdf" && page != 1 ? " --page " + page.ToString(CultureInfo.InvariantCulture) :
            mode == "poster" || mode == "video-frame" ? " --ext " + Path.GetExtension(source).TrimStart('.').ToLowerInvariant() +
                (mode == "video-frame" ? " --position-ms " + positionMs.ToString(CultureInfo.InvariantCulture) + (copy ? " --copy" : "") : "") : ""),
            failed, current, out result, started, cancellation,
            mode == "poster" ? 1400 : mode == "video-frame" ? 1250 :
            mode == "raw" || mode == "font" ? 4500 : 1800);
        if (status != null) return status == "unsupported-type" && mode == "raw" ? failed : status;
        return ValidateImage(result, mode, output, current, data, ref kind, page, positionMs, copy);
    }

    internal static string ValidateImage(Dictionary<string, object> result, string mode, string output,
        Func<bool> current, Dictionary<string, object> data, ref string kind, int page, int positionMs, bool copy)
    {
        string failed = Failure(mode);
        object format;
        if (result != null && result.TryGetValue("format", out format))
        {
            kind = format as string;
            if ((kind != "jpg" && kind != "png") ||
                ((mode == "jpeg" || mode == "poster" || mode == "raw" || mode == "video-frame") && kind != "jpg")) return failed;
        }
        int w = PositiveInt(result, "width"), h = PositiveInt(result, "height"),
            dw = PositiveInt(result, "imageWidth"), dh = PositiveInt(result, "imageHeight");
        int pages = mode == "pdf" ? PositiveInt(result, "pageCount") : 0;
        if (w == 0 || h == 0 || dw == 0 || dh == 0 || dw > w || dh > h ||
            (mode == "pdf" && (pages < page || PositiveInt(result, "page") != page))) return failed;
        if (!WithinSourcePixels(mode, (uint)w, (uint)h) || dw > 2048 || dh > 2048 || dw * dh > 3000000)
            return "too-many-pixels";
        if ((File.GetAttributes(output) & FileAttributes.ReparsePoint) != 0) return failed;
        using (var stream = File.OpenRead(output))
        {
            if (stream.Length > PreviewImages.ByteLimit) return "too-large";
            uint actualWidth, actualHeight;
            bool exif, animated;
            if (!PreviewRequest.ImageDimensions(stream, stream.Length, kind, current,
                out actualWidth, out actualHeight, out exif, out animated) || animated || exif || actualWidth != dw || actualHeight != dh)
                return failed;
        }
        data["width"] = w; data["height"] = h;
        data["imageWidth"] = dw; data["imageHeight"] = dh;
        object stillOnly;
        if ((mode == "webp-first" || mode == "gif") && result.TryGetValue("stillOnly", out stillOnly) &&
            Object.Equals(stillOnly, true)) data["stillOnly"] = true;
        if (mode == "poster") data["poster"] = true;
        if (mode == "font")
        {
            object font;
            if (!result.TryGetValue("font", out font) || !(font is Dictionary<string, object>)) return failed;
            data["font"] = font;
        }
        if (mode == "video-frame")
        {
            object time, next, copied;
            if (!result.TryGetValue("frameTime100ns", out time) || !(time is int || time is long) ||
                Convert.ToInt64(time) < 0 || Convert.ToInt64(time) > 6048000000000L) return failed;
            data["frameTime100ns"] = time;
            if (result.TryGetValue("nextPositionMs", out next) && next is int && (int)next > positionMs)
                data["nextPositionMs"] = next;
            if (copy)
                data["clipboardStatus"] = result.TryGetValue("clipboardStatus", out copied) &&
                    (Object.Equals(copied, "ok") || Object.Equals(copied, "busy")) ? copied : "failed";
        }
        if (pages > 0) data["pageCount"] = pages;
        return null;
    }

    internal static string Probe(string worker, string source, string ext, string kind, Func<bool> current,
        Dictionary<string, object> data, WaitHandle[] cancellation, out int duration, string poster, string asset = null,
        Action started = null, bool seekCover = false, Action<FileStream> keepCover = null)
    {
        duration = 0;
        Dictionary<string, object> result;
        string status = Run(worker, "probe-or-poster \"" + source + "\" \"" + poster + "\" --ext " + ext +
            (asset == null ? (seekCover ? " --cover" : "") : " --stage \"" + asset + "\""), "media-failed", current,
            out result, started, cancellation, asset != null ? 6500 :
                seekCover || new FileInfo(source).Length >= 8 * 1024 * 1024 ? 4000 : 1600);
        if (status != null) return status;
        object decision;
        if (kind == "video" && result.TryGetValue("poster", out decision) && Object.Equals(decision, true))
        {
            string format = "jpg";
            return ValidateImage(result, "poster", poster, current, data, ref format, 1, 0, false);
        }
        if (!result.TryGetValue("playable", out decision) || !Object.Equals(decision, true)) return "media-failed";
        duration = PositiveInt(result, "durationMs");
        int w = PositiveInt(result, "width"), h = PositiveInt(result, "height");
        if (duration == 0 || duration > 604800000 || (kind == "video"
            ? w == 0 || h == 0 || w > 4096 || h > 4096 || w * h > 9000000
            : w != 0 || h != 0)) return "media-failed";
        var media = new Dictionary<string, object> { {"kind",kind}, {"asset","media." + ext},
            {"durationMs",duration}, {"width",w}, {"height",h} };
        if (kind == "video" && result.TryGetValue("cover", out decision) && Object.Equals(decision,true))
        {
            string format = "jpg";
            var checkedImage = new Dictionary<string,object>();
            string cover = Path.Combine(Path.GetDirectoryName(poster), "media-cover.jpg");
            File.Move(poster, cover);
            var pin = keepCover == null ? null : PreviewLinkedFile.OpenLocal(cover, FileAccess.Read, FileShare.Read);
            try
            {
                PreviewEdit.Version version;
                if (pin != null && (!PreviewEdit.IsLocalHandle(pin, cover, out version) || version.Links != 1))
                    return "media-failed";
                status = ValidateImage(result, "poster", cover, current, checkedImage, ref format, 1, 0, false);
                if (status != null) return status;
                if (pin != null) { keepCover(pin); pin = null; }
            }
            finally { if (pin != null) pin.Dispose(); }
            media["cover"] = true;
        }
        data["media"] = media;
        return null;
    }

    internal static string StagePlayback(string worker, string source, string output, Func<bool> current,
        WaitHandle[] cancellation)
    {
        Dictionary<string, object> result;
        return Run(worker, "stage-playback \"" + source + "\" \"" + output + "\"", "media-failed",
            current, out result, null, cancellation, 6500);
    }

    internal static string CopyPlaybackDigest(string worker, string source, string output, Func<bool> current)
    {
        Dictionary<string, object> result;
        object hash;
        if (Run(worker, "stage-playback-verified \"" + source + "\" \"" + output + "\"", "media-failed",
            current, out result, null, null, 6500) != null || !result.TryGetValue("sha256", out hash)) return null;
        var digest = hash as string;
        return digest != null && digest.Length == 64 ? digest : null;
    }

    internal static string PdfText(string worker, string source, string temporary, Func<bool> current, WaitHandle stop, int page)
    {
        Dictionary<string, object> result;
        string failure = Run(worker, "pdf-text \"" + source + "\" \"" + temporary + "\"" +
            (page > 0 ? " --page " + page.ToString(CultureInfo.InvariantCulture) : ""), "failed", current,
            out result, null, stop == null ? null : new[] { stop });
        if (failure != null) return failure == "timeout" ? "timeout" : "failed";
        object status;
        return result.TryGetValue("status", out status) && status is string ? (string)status : "failed";
    }

    private static string Run(string worker, string arguments, string failed, Func<bool> current,
        out Dictionary<string, object> result, Action started, WaitHandle[] cancellation, int milliseconds = 1800)
    {
        result = null;
        if (worker == null || !File.Exists(worker) || !current()) return failed;
        var clock = Stopwatch.StartNew();
        using (var job = Process.Start(new ProcessStartInfo(worker, arguments)
        {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true,
            WorkingDirectory = Path.GetDirectoryName(worker)
        }))
        {
            if (job == null) return failed;
            // Font JSON may exceed the anonymous pipe's default capacity.
            // Other worker replies are fixed-size and fit without a reader task.
            Task<string> fontReply = arguments.StartsWith("font ", StringComparison.Ordinal)
                ? job.StandardOutput.ReadToEndAsync() : null;
            try
            {
                if (started != null) started();
                using (var exited = new EventWaitHandle(false, EventResetMode.ManualReset))
                {
                    exited.SafeWaitHandle.Dispose();
                    exited.SafeWaitHandle = new SafeWaitHandle(job.Handle, false);
                    var signals = new WaitHandle[1 + (cancellation == null ? 0 : cancellation.Length)];
                    signals[0] = exited;
                    if (cancellation != null) Array.Copy(cancellation, 0, signals, 1, cancellation.Length);
                    while (current())
                    {
                        int remaining = (int)Math.Max(0, milliseconds - clock.ElapsedMilliseconds);
                        if (remaining == 0) { if (job.HasExited) break; return "timeout"; }
                        int signal = WaitHandle.WaitAny(signals, Math.Min(40, remaining));
                        if (signal == 0) break;
                        // Change hints need not invalidate this selection. A sticky
                        // hint must neither spin on WaitAny nor defeat the deadline.
                        if (signal != WaitHandle.WaitTimeout && current() && exited.WaitOne(Math.Min(8, remaining))) break;
                    }
                }
                if (!current() || !job.HasExited) return failed;
                if (job.ExitCode == 3) return "too-many-pixels";
                if (job.ExitCode == 4) return "too-large";
                if (job.ExitCode == 5) return "unsupported-type";
                if (job.ExitCode == 6) return "image-codec-unavailable";
                if (job.ExitCode == 7 && arguments.StartsWith("probe-or-poster ", StringComparison.Ordinal))
                    return "video-track-unavailable";
                if (job.ExitCode == 1460) return "timeout";
                if (job.ExitCode != 0) return failed;
                try { result = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(
                    fontReply == null ? job.StandardOutput.ReadToEnd() : fontReply.GetAwaiter().GetResult()); }
                catch (ArgumentException) { return failed; }
                return result == null ? failed : null;
            }
            finally
            {
                bool running = !job.HasExited;
#if PREVIEW_LIFECYCLE_AUDIT
                var observe = ObserveExit;
                bool superseded = observe != null && !current();
#endif
                if (running) Stop(job);
#if PREVIEW_LIFECYCLE_AUDIT
                if (observe != null) observe(job.Id, running, superseded, job.ExitCode);
#endif
            }
        }
    }

    private static int PositiveInt(Dictionary<string, object> result, string key)
    {
        object value;
        return result != null && result.TryGetValue(key, out value) && value is int && (int)value > 0 ? (int)value : 0;
    }

    private static void Stop(Process job)
    {
        try { job.Kill(); }
        catch (InvalidOperationException) { }
        job.WaitForExit();
    }
}
