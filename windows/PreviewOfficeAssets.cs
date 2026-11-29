using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading;
using System.Xml.Linq;

internal sealed partial class PreviewOffice
{
    private void WordImages(XElement block, Dictionary<string, Relationship> relationships)
    {
        if (relationships == null) return;
        XName legacy = XName.Get("imagedata", "urn:schemas-microsoft-com:vml");
        foreach (var drawing in block.Descendants().Where(x => x.Name == A + "blip" || x.Name == legacy))
        {
            string id = (string)drawing.Attribute(R + (drawing.Name == legacy ? "id" : "embed"));
            Relationship rel;
            if (id == null || !relationships.TryGetValue(id, out rel) || rel.Type != "image" || rel.Target == null ||
                !rel.Target.StartsWith("word/media/", StringComparison.Ordinal)) continue;
            string name;
            if (!imageNames.TryGetValue(rel.Target, out name))
            {
                if (imageAttempts >= 16 || imageClock.ElapsedMilliseconds >= 4200) { output.Truncated = true; return; }
                name = WordImage(rel.Target);
                imageNames.Add(rel.Target, name);
            }
            if (name != null) output.Add("![Embedded image](../" + name + ")\n\n");
            if (output.Full) return;
        }
    }

    private string WordImage(string target)
    {
        Part part;
        if (!parts.TryGetValue(target, out part)) return null;
        string mode = MediaWorker.Mode(Path.GetExtension(target).TrimStart('.').ToLowerInvariant());
        if (mode != "jpeg" && mode != "png" && mode != "gif" && mode != "bmp" && mode != "tiff" && mode != "webp") return null;
        int limit = Math.Min(PartLimit, imageBudget);
        long length = part.Entry.Length;
        if (length < 1 || length > limit || part.Entry.CompressedLength > PartLimit) { output.Truncated = true; return null; }
        imageAttempts++;
        clock.Stop();
        try
        {
            using (var stream = part.Entry.Open())
            using (var bounded = new MemoryStream((int)length))
            {
                Func<bool> running = () => current() && imageClock.ElapsedMilliseconds < 4200;
                byte[] bytes = new byte[65536];
                uint crc = UInt32.MaxValue;
                int count;
                long left = length;
                while (left > 0 && running() &&
                    (count = stream.Read(bytes, 0, (int)Math.Min(bytes.Length, left))) != 0)
                {
                    crc = PreviewOverview.UpdateCrc(crc, bytes, 0, count);
                    bounded.Write(bytes, 0, count);
                    left -= count;
                    imageBudget -= count;
                }
                if (!running() || left != 0 || stream.ReadByte() != -1 || ~crc != part.Crc) return null;
                bounded.Position = 0;
                var asset = stageImage(bounded, mode, running) as Dictionary<string, object>;
                if (asset == null) return null;
                images.Add(asset);
                return (string)asset["asset"];
            }
        }
        catch (InvalidDataException) { return null; }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
        catch (System.ComponentModel.Win32Exception) { return null; }
        finally { clock.Start(); }
    }
}

internal sealed partial class PreviewRequest
{
    private readonly List<PreviewImages.Lease> officeImages = new List<PreviewImages.Lease>();
    private int officeImageOutputBytes = 24 * 1024 * 1024, officeImagePixels = 20 * 1000 * 1000;

    private object StageOfficeImage(Stream input, string mode, string worker, PreviewImages cache, Func<bool> current,
        WaitHandle[] cancellation)
    {
        string source = Path.Combine(directory, "office-image-input.tmp"), output = Path.Combine(directory, "office-image-output.tmp");
        using (PreviewOverview.PinParents(directory))
        using (PreviewOverview.Pin(directory))
        {
            bool created = false;
            try
            {
                using (var file = new FileStream(source, FileMode.CreateNew, FileAccess.Write, FileShare.None))
                {
                    created = true;
                    input.CopyTo(file);
                }
                bool forSlide = mode.StartsWith("slide:", StringComparison.Ordinal);
                if (forSlide) mode = mode.Substring(6);
                string kind;
                var result = new Dictionary<string, object>();
                if (officeImageOutputBytes <= 0 || officeImagePixels <= 0 ||
                    MediaWorker.Prepare(worker, mode, source, output, current, result, out kind, cancellation: cancellation) != null ||
                    !current()) return null;
                int bytes = (int)new FileInfo(output).Length, pixels = (int)result["imageWidth"] * (int)result["imageHeight"];
                if (bytes > officeImageOutputBytes || pixels > officeImagePixels) return null;
                if (forSlide) { officeImageOutputBytes -= bytes; officeImagePixels -= pixels; return File.ReadAllBytes(output); }
                var lease = cache.Stage(Path.GetDirectoryName(directory), kind, null, output);
                officeImages.Add(lease);
                officeImageOutputBytes -= bytes;
                officeImagePixels -= pixels;
                result["asset"] = lease.Name;
                return result;
            }
            finally
            {
                if (created) File.Delete(source);
                File.Delete(output);
            }
        }
    }
}
