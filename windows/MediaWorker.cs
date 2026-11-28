using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Web.Script.Serialization;

internal static class MediaWorker
{
    // Null denotes success; otherwise return a short status code without any path or decoder text.
    internal static string Prepare(string worker, string mode, string source, string output,
        Func<bool> current, Dictionary<string, object> data, Action started = null)
    {
        string failed = mode == "poster" ? "media-failed" : "invalid-image";
        if (worker == null || !File.Exists(worker) || !current()) return failed;
        using (var job = Process.Start(new ProcessStartInfo(worker, mode + " \"" + source + "\" \"" + output + "\"")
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
                while (!job.WaitForExit(25))
                {
                    if (!current()) return failed;
                    if (clock.ElapsedMilliseconds >= 1800) return "timeout";
                }
                if (!current()) return failed;
                if (job.ExitCode == 3) return "too-many-pixels";
                if (job.ExitCode == 4) return "too-large";
                if (job.ExitCode != 0) return failed;
                Dictionary<string, int> result;
                try { result = new JavaScriptSerializer().Deserialize<Dictionary<string, int>>(job.StandardOutput.ReadToEnd()); }
                catch (ArgumentException) { return failed; }
                int w, h, dw, dh;
                if (result == null || !result.TryGetValue("width", out w) || !result.TryGetValue("height", out h) ||
                    !result.TryGetValue("imageWidth", out dw) || !result.TryGetValue("imageHeight", out dh) ||
                    w < 1 || h < 1 || w > 8192 || h > 8192 || (long)w * h > 12000000 ||
                    dw < 1 || dh < 1 || dw > w || dh > h || dw > 2048 || dh > 2048 || dw * dh > 3000000)
                    return failed;
                if ((File.GetAttributes(output) & FileAttributes.ReparsePoint) != 0) return failed;
                using (var stream = File.OpenRead(output))
                {
                    if (stream.Length > PreviewImages.ByteLimit) return "too-large";
                    if (stream.Length < 4 || mode != "png" && (stream.ReadByte() != 0xff || stream.ReadByte() != 0xd8))
                        return failed;
                }
                data["width"] = w; data["height"] = h;
                data["imageWidth"] = dw; data["imageHeight"] = dh;
                if (mode == "poster") data["poster"] = true;
                return null;
            }
            finally { if (!job.HasExited) Stop(job); }
        }
    }

    private static void Stop(Process job)
    {
        try { job.Kill(); }
        catch (InvalidOperationException) { }
        job.WaitForExit();
    }
}
