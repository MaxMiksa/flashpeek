using System;
using System.Collections.Generic;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.Linq;
using System.Text;
using System.Web.Script.Serialization;

internal static class RequestTests
{
    public static void Main(string[] args)
    {
        string fixtures = Path.Combine(Path.GetFullPath(args[0]), Guid.NewGuid().ToString("N"));
        string root = Path.Combine(fixtures, "windows");
        Directory.CreateDirectory(fixtures);
        var md = Path.Combine(fixtures, "Markdown.md");
        var png = Path.Combine(fixtures, "image.png");
        var jpg = Path.Combine(fixtures, "image.jpg");
        var unknown = Path.Combine(fixtures, "document.pdf");
        try
        {
            File.WriteAllText(md, "# 中文 😀\r\n\r\nHello", Encoding.UTF8);
            using (PreviewRequest.Stage(md, root))
            {
                var data = ReadRequest(root);
                Require((string)data["body"] == "# 中文 😀\n\nHello", "UTF-8, BOM, and line endings");
                Require(!(bool)data["openable"] && !data.ContainsKey("editable") &&
                    !data.ContainsKey("saveMode") && !data.ContainsKey("path"), "read-only, without original path");
            }
            Require(!Directory.EnumerateFileSystemEntries(root).Any(), "cleans up a finished text request");

            File.WriteAllText(md, new string('a', 8191) + "😀" + new string('b', 160 * 1024));
            using (PreviewRequest.Stage(md, root))
            {
                var data = ReadRequest(root);
                Require((bool)data["truncated"] && ((string)data["body"]).Length == 8191, "bounds source and keeps UTF-16 pairs");
            }
            File.WriteAllBytes(md, new byte[] { 0xC0, 0x01 });
            Require(PreviewRequest.Stage(md, root) == null, "rejects invalid UTF-8");
            File.WriteAllBytes(md, new byte[] { 0x41, 0x00, 0x42 });
            Require(PreviewRequest.Stage(md, root) == null, "rejects binary data");
            File.WriteAllText(unknown, "not a previewable format");
            Require(PreviewRequest.Stage(unknown, root) == null, "rejects unsupported formats");

            using (var bitmap = new Bitmap(3, 2))
            {
                bitmap.Save(png, ImageFormat.Png);
                bitmap.Save(jpg, ImageFormat.Jpeg);
            }
            foreach (string file in new[] { png, jpg })
                using (PreviewRequest.Stage(file, root))
                {
                    var data = ReadRequest(root);
                    var image = (string)data["image"];
                    Require((int)data["width"] == 3 && (int)data["height"] == 2 &&
                        File.ReadAllBytes(Path.Combine(root, image)).SequenceEqual(File.ReadAllBytes(file)),
                        "stages the original bounded PNG/JPEG bytes with dimensions");
                }
            Require(!Directory.EnumerateFileSystemEntries(root).Any(), "cleans up finished image assets");

            var bytes = File.ReadAllBytes(png);
            var animationControl = new byte[] { 0, 0, 0, 8, 0x61, 0x63, 0x54, 0x4C, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0 };
            File.WriteAllBytes(png, bytes.Take(33).Concat(animationControl).Concat(bytes.Skip(33)).ToArray());
            Require(PreviewRequest.Stage(png, root) == null, "rejects APNG");
            bytes[16] = 0x10;
            File.WriteAllBytes(png, bytes);
            Require(PreviewRequest.Stage(png, root) == null, "rejects unbounded image dimensions");
            Console.WriteLine("Windows preview request tests passed.");
        }
        finally
        {
            foreach (string file in new[] { md, png, jpg, unknown }) File.Delete(file);
            if (Directory.Exists(root) && !Directory.EnumerateFileSystemEntries(root).Any()) Directory.Delete(root);
            if (!Directory.EnumerateFileSystemEntries(fixtures).Any()) Directory.Delete(fixtures);
        }
    }

    private static Dictionary<string, object> ReadRequest(string root)
    {
        string file = Path.Combine(Directory.EnumerateDirectories(root).Single(), "request.bcpreview");
        return new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(File.ReadAllText(file));
    }

    private static void Require(bool result, string description)
    {
        if (!result) throw new Exception(description);
    }
}
