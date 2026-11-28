using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.Web.Script.Serialization;

internal static class MediaWorker
{
    internal static bool TryPrepare(string worker, string mode, string source, string output,
        Func<bool> current, Dictionary<string, object> data, Action started = null)
    {
        if (worker == null || !File.Exists(worker) || !current()) return false;
        using (var job = Process.Start(new ProcessStartInfo(worker, mode + " \"" + source + "\" \"" + output + "\"")
        {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true,
            WorkingDirectory = Path.GetDirectoryName(worker)
        }))
        {
            if (job == null) return false;
            var clock = Stopwatch.StartNew();
            try { if (started != null) started(); }
            catch
            {
                Stop(job);
                throw;
            }
            while (!job.WaitForExit(25))
            {
                if (current() && clock.ElapsedMilliseconds < 1800) continue;
                Stop(job);
                return false;
            }
            if (job.ExitCode != 0 || !current()) return false;
            var result = new JavaScriptSerializer().Deserialize<Dictionary<string, int>>(job.StandardOutput.ReadToEnd());
            int w, h, dw, dh;
            if (result == null || !result.TryGetValue("width", out w) || !result.TryGetValue("height", out h) ||
                !result.TryGetValue("imageWidth", out dw) || !result.TryGetValue("imageHeight", out dh) ||
                w < 1 || h < 1 || w > 8192 || h > 8192 || (long)w * h > 12000000 ||
                dw < 1 || dh < 1 || dw > w || dh > h || dw > 2048 || dh > 2048 || dw * dh > 3000000)
                return false;
            long size = new FileInfo(output).Length;
            if (size < 1 || size > 12 * 1024 * 1024) return false;
            data["width"] = w; data["height"] = h;
            data["imageWidth"] = dw; data["imageHeight"] = dh;
            if (mode == "poster") data["poster"] = true;
            return true;
        }
    }

    private static void Stop(Process job)
    {
        try { job.Kill(); }
        catch (InvalidOperationException) { }
        job.WaitForExit();
    }
}
