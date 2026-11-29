using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Threading;
using System.Web.Script.Serialization;
using Microsoft.Win32.SafeHandles;

internal static class MediaWorker
{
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
            case "png": case "webp": case "bmp": case "gif": case "ico": case "pdf":
            case "heic": case "heif": case "avif": return ext;
            default: return null;
        }
    }

    internal static string OutputKind(string mode) { return mode == "jpeg" || mode == "poster" ? "jpg" : "png"; }

    internal static bool WithinSourcePixels(string mode, uint width, uint height)
    {
        bool wide = mode == "jpeg" || mode == "pdf";
        uint side = wide ? 12000u : 8192u;
        return width <= side && height <= side && width * height <= (wide ? 50000000u : 12000000u);
    }

    internal static string Failure(string mode)
    {
        return mode == "poster" ? "media-failed" : mode == "pdf" ? "invalid-pdf" : "invalid-image";
    }

    // Null denotes success; otherwise return a short status code without any path or decoder text.
    internal static string Prepare(string worker, string mode, string source, string output,
        Func<bool> current, Dictionary<string, object> data, out string kind,
        Action started = null, WaitHandle[] cancellation = null, int page = 1)
    {
        kind = OutputKind(mode);
        string failed = Failure(mode);
        Dictionary<string, object> result;
        string status = Run(worker, mode + " \"" + source + "\" \"" + output + "\"" +
            (mode == "pdf" && page != 1 ? " --page " + page.ToString(CultureInfo.InvariantCulture) :
            mode == "poster" ? " --ext " + Path.GetExtension(source).TrimStart('.').ToLowerInvariant() : ""),
            failed, current, out result, started, cancellation, mode == "poster" ? 4500 : 1800);
        if (status != null) return status;
        object format;
        if (result != null && result.TryGetValue("format", out format))
        {
            kind = format as string;
            if ((kind != "jpg" && kind != "png") ||
                ((mode == "jpeg" || mode == "poster") && kind != "jpg")) return failed;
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
        if (mode == "poster") data["poster"] = true;
        if (pages > 0) data["pageCount"] = pages;
        return null;
    }

    internal static string Probe(string worker, string source, string ext, string kind, Func<bool> current,
        Dictionary<string, object> data, WaitHandle[] cancellation)
    {
        Dictionary<string, object> result;
        string status = Run(worker, "probe \"" + source + "\" " + ext, "media-failed", current,
            out result, null, cancellation, 4500);
        if (status != null) return status;
        int duration = PositiveInt(result, "durationMs"), w = PositiveInt(result, "width"), h = PositiveInt(result, "height");
        if (duration == 0 || duration > 604800000 || kind == "video" &&
            (w == 0 || h == 0 || w > 2048 || h > 2048 || w * h > 3000000)) return "media-failed";
        data["media"] = new { kind, asset = "media." + ext, durationMs = duration, width = w, height = h };
        return null;
    }

    internal static string PdfText(string worker, string source, string temporary, Func<bool> current, WaitHandle stop, int page)
    {
        Dictionary<string, object> result;
        string failure = Run(worker, "pdf-text \"" + source + "\" \"" + temporary + "\"" +
            (page > 0 ? " --page " + page.ToString(CultureInfo.InvariantCulture) : ""), "failed", current,
            out result, null, new[] { stop });
        if (failure != null) return failure == "timeout" ? "timeout" : "failed";
        object status;
        return result.TryGetValue("status", out status) && status is string ? (string)status : "failed";
    }

    private static string Run(string worker, string arguments, string failed, Func<bool> current,
        out Dictionary<string, object> result, Action started, WaitHandle[] cancellation, int milliseconds = 1800)
    {
        result = null;
        if (worker == null || !File.Exists(worker) || !current()) return failed;
        using (var job = Process.Start(new ProcessStartInfo(worker, arguments)
        {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true,
            WorkingDirectory = Path.GetDirectoryName(worker)
        }))
        {
            if (job == null) return failed;
            var clock = Stopwatch.StartNew();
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
                        int signal = WaitHandle.WaitAny(signals, (int)Math.Max(0, milliseconds - clock.ElapsedMilliseconds));
                        if (signal == 0) break;
                        if (signal == WaitHandle.WaitTimeout) return "timeout";
                    }
                }
                if (!current() || !job.HasExited) return failed;
                if (job.ExitCode == 3) return "too-many-pixels";
                if (job.ExitCode == 4) return "too-large";
                if (job.ExitCode == 5) return "unsupported-type";
                if (job.ExitCode == 6) return "image-codec-unavailable";
                if (job.ExitCode == 1460) return "timeout";
                if (job.ExitCode != 0) return failed;
                try { result = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(job.StandardOutput.ReadToEnd()); }
                catch (ArgumentException) { return failed; }
                return result == null ? failed : null;
            }
            finally { if (!job.HasExited) Stop(job); }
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
