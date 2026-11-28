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
        var config = Path.Combine(fixtures, "config.toml");
        var script = Path.Combine(fixtures, "script.ps1");
        var env = Path.Combine(fixtures, ".env.toml");
        var alias = Path.Combine(fixtures, "linked.toml");
        try
        {
            File.WriteAllText(md, "# 中文 😀\r\n\r\nHello", Encoding.UTF8);
            using (var request = PreviewRequest.Stage(md, root))
            {
                var data = ReadRequest(root);
                Require((string)data["body"] == "# 中文 😀\n\nHello", "UTF-8, BOM, and line endings");
                Require(!(bool)data["openable"] && (bool)data["editable"] &&
                    !data.ContainsKey("saveMode") && !data.ContainsKey("path"), "autosave without exposing original path");
                Require(Save(request, root, 1, "# 已编辑 😀\n\nHello") == "saved", "first autosave");
                Require(File.ReadAllBytes(md).SequenceEqual(Encoding.UTF8.GetPreamble().Concat(
                    Encoding.UTF8.GetBytes("# 已编辑 😀\r\n\r\nHello"))), "preserves the BOM and CRLF on disk");
                Require(Save(request, root, 2, "# 又改了\n\nHello") == "saved", "updates the baseline after each save");
                File.WriteAllText(md, "External change", Encoding.UTF8);
                Require(Save(request, root, 3, "Uncommitted draft") == "conflict" &&
                    File.ReadAllText(md) == "External change", "does not overwrite changes on disk");
            }
            Require(!Directory.EnumerateFileSystemEntries(root).Any(), "cleans up a finished text request");

            bool began = false;
            using (var request = PreviewRequest.Stage(md, root, begin: candidate => {
                string dir = Directory.EnumerateDirectories(root).Single();
                Require(File.Exists(Path.Combine(dir, "preparing")) &&
                    new FileInfo(Path.Combine(dir, "request.bcpreview")).Length == 0,
                    "early launch sees only a placeholder");
                began = true;
            }))
            {
                Require(began && (string)ReadRequest(root)["body"] == "External change",
                    "atomic publication exposes the complete text after preparation");
            }
            began = false;
            Require(PreviewRequest.Stage(md, root, begin: candidate => began = true, publish: () => !began) == null &&
                began && !Directory.EnumerateFileSystemEntries(root).Any(), "cancelled publication leaves no staged files");

            File.WriteAllText(config, "mode = 'original'\n");
            using (var request = PreviewRequest.Stage(config, root))
            {
                Require((bool)ReadRequest(root)["editable"], "a complete TOML config can autosave");
                Require(Save(request, root, 1, "mode = 'changed'\n") == "saved" &&
                    File.ReadAllText(config) == "mode = 'changed'\n", "a TOML config writes back to its original");
                Require(Save(request, root, 2, new string('a', 8193)) == "limit", "write side independently bounds lines");
            }
            File.WriteAllText(script, "Write-Output 'example'\n");
            using (PreviewRequest.Stage(script, root))
            {
                var data = ReadRequest(root);
                Require((string)data["saveMode"] == "manual" && !data.ContainsKey("editable"), "scripts require Ctrl+S");
            }
            File.WriteAllText(env, "SECRET = 'example'\n");
            using (PreviewRequest.Stage(env, root))
                Require(ReadOnly(root), "actual environment variants stay read-only even with a config extension");
            Require(CreateHardLink(alias, config, IntPtr.Zero), "create a hard-link fixture");
            using (PreviewRequest.Stage(config, root))
                Require(ReadOnly(root), "hard-linked originals stay read-only");
            File.Delete(alias);
            File.SetAttributes(config, FileAttributes.ReadOnly);
            try
            {
                using (PreviewRequest.Stage(config, root)) Require(ReadOnly(root), "read-only originals stay read-only");
            }
            finally { File.SetAttributes(config, FileAttributes.Normal); }
            File.WriteAllText(config, "a = 1\r\nb = 2\n");
            using (PreviewRequest.Stage(config, root)) Require(ReadOnly(root), "mixed line endings stay read-only");

            File.WriteAllText(md, new string('a', 8191) + "😀" + new string('b', 160 * 1024));
            using (PreviewRequest.Stage(md, root))
            {
                var data = ReadRequest(root);
                Require((bool)data["truncated"] && !data.ContainsKey("editable") &&
                    ((string)data["body"]).Length == 8191, "truncated previews are read-only and keep UTF-16 pairs");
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
            foreach (string file in new[] { md, png, jpg, unknown, config, script, env, alias }) File.Delete(file);
            if (Directory.Exists(root) && !Directory.EnumerateFileSystemEntries(root).Any()) Directory.Delete(root);
            if (!Directory.EnumerateFileSystemEntries(fixtures).Any()) Directory.Delete(fixtures);
        }
    }

    private static Dictionary<string, object> ReadRequest(string root)
    {
        string file = Path.Combine(Directory.EnumerateDirectories(root).Single(), "request.bcpreview");
        return new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(File.ReadAllText(file));
    }

    private static bool ReadOnly(string root)
    {
        var data = ReadRequest(root);
        return !data.ContainsKey("editable") && !data.ContainsKey("saveMode");
    }

    private static string Save(PreviewRequest request, string root, int revision, string body)
    {
        var dir = Directory.EnumerateDirectories(root).Single();
        var serializer = new JavaScriptSerializer();
        File.WriteAllText(Path.Combine(dir, "save.json"), serializer.Serialize(new { revision, body }));
        request.CheckSave();
        var response = serializer.Deserialize<Dictionary<string, object>>(File.ReadAllText(Path.Combine(dir, "save-result.json")));
        Require((int)response["revision"] == revision, "acknowledges the current revision");
        return (string)response["status"];
    }

    [System.Runtime.InteropServices.DllImport("kernel32.dll", CharSet = System.Runtime.InteropServices.CharSet.Unicode, SetLastError = true)]
    private static extern bool CreateHardLink(string link, string existing, IntPtr reserved);

    private static void Require(bool result, string description)
    {
        if (!result) throw new Exception(description);
    }
}
