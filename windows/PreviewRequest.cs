using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Text;
using System.Web.Script.Serialization;

internal sealed class PreviewRequest : IDisposable
{
    private const int TextLimit = 160 * 1024, ImageLimit = 12 * 1024 * 1024;
    private static readonly UTF8Encoding Utf8 = new UTF8Encoding(false, true);
    private static readonly HashSet<string> TextExtensions = new HashSet<string>(
        ("txt text md markdown rst adoc org log csv tsv json jsonc yaml yml toml ini xml sql css scss less " +
         "c h cpp hpp cs java go rs swift kt vue svelte js mjs cjs ts tsx jsx py ps1 psm1 sh bash zsh " +
         "bat cmd html htm svg reg vbs lua pl rb php").Split(' '), StringComparer.OrdinalIgnoreCase);
    private static readonly HashSet<string> TextNames = new HashSet<string>(
        new[] { "readme", "license", "dockerfile", "makefile", ".gitignore", ".gitattributes", ".env.example" },
        StringComparer.OrdinalIgnoreCase);
    private static readonly string[] Markers = { "request.bcpreview", "ready", "failed", "open", "closed", "recycle", "blocked" };

    private readonly string directory;
    internal readonly string Original;

    private PreviewRequest(string directory, string original)
    {
        this.directory = directory;
        Original = original;
    }

    internal static PreviewRequest Stage(string source, string root = null)
    {
        if (String.IsNullOrEmpty(source) || source.Length < 4 || source[1] != ':' || source[2] != '\\')
            return null;
        var drive = new DriveInfo(source.Substring(0, 3)).DriveType;
        if (drive != DriveType.Fixed && drive != DriveType.Removable && drive != DriveType.CDRom &&
            drive != DriveType.Ram) return null;

        var name = Path.GetFileName(source);
        if (name.Length == 0 || name.Length > 255) return null;
        var ext = Path.GetExtension(name).TrimStart('.').ToLowerInvariant();
        var imageKind = ext == "png" ? "png" : ext == "jpg" || ext == "jpeg" ? "jpg" : null;
        if (imageKind == null && !TextExtensions.Contains(ext) && !TextNames.Contains(name)) return null;

        const FileAttributes skip = FileAttributes.Directory | FileAttributes.Device | FileAttributes.Offline |
            (FileAttributes)0x00440000; // RecallOnOpen / RecallOnDataAccess
        if ((File.GetAttributes(source) & skip) != 0) return null;

        var data = new Dictionary<string, object> {
            { "name", name }, { "openable", false },
            { "zh", CultureInfo.CurrentUICulture.TwoLetterISOLanguageName == "zh" }
        };
        byte[] image = null;
        using (var stream = new FileStream(source, FileMode.Open, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
        {
            long size = stream.Length;
            data["size"] = size;
            if (imageKind == null)
            {
                if (!ReadText(stream, size, ext, data)) return null;
            }
            else
            {
                if (size == 0 || size > ImageLimit) return null;
                image = new byte[(int)size];
                if (Read(stream, image) != image.Length || stream.Length != size) return null;
                uint width, height;
                if (!ImageDimensions(image, imageKind, out width, out height) ||
                    width == 0 || height == 0 || width > 8192 || height > 8192 || width * height > 12000000)
                    return null;
                data["width"] = width;
                data["height"] = height;
            }
        }

        var id = Guid.NewGuid();
        root = root ?? EnsureRoot();
        var directory = Path.Combine(root, id.ToString("D"));
        Directory.CreateDirectory(directory);
        var request = new PreviewRequest(directory, source);
        try
        {
            if (image != null)
            {
                string asset = AssetName(id, imageKind);
                File.WriteAllBytes(Path.Combine(root, asset), image);
                data["image"] = asset;
            }
            File.WriteAllText(Path.Combine(directory, "request.bcpreview"),
                new JavaScriptSerializer().Serialize(data), Utf8);
            return request;
        }
        catch
        {
            request.Dispose();
            throw;
        }
    }

    private static bool ReadText(Stream stream, long size, string ext, Dictionary<string, object> data)
    {
        var bytes = new byte[(int)Math.Min(size, TextLimit)];
        int count = Read(stream, bytes);
        bool truncated = size > count || stream.Length > count;
        int bom = count >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF ? 3 : 0;
        var chars = new char[count - bom];
        int length;
        try { length = Utf8.GetDecoder().GetChars(bytes, bom, count - bom, chars, 0, !truncated); }
        catch (DecoderFallbackException) { return false; }

        for (int i = 0; i < length; i++)
        {
            char c = chars[i];
            if (c < ' ' && c != '\t' && c != '\r' && c != '\n') return false;
        }
        var lines = new string(chars, 0, length).Replace("\r\n", "\n").Replace('\r', '\n').Split('\n');
        int lineCount = Math.Min(lines.Length, 4000);
        truncated |= lines.Length > lineCount;
        for (int i = 0; i < lineCount; i++)
        {
            if (lines[i].Length <= 8192) continue;
            lines[i] = lines[i].Substring(0, Char.IsHighSurrogate(lines[i][8191]) ? 8191 : 8192);
            truncated = true;
        }
        data["ext"] = ext;
        data["truncated"] = truncated;
        data["body"] = String.Join("\n", lines, 0, lineCount);
        return true;
    }

    private static int Read(Stream stream, byte[] buffer)
    {
        int total = 0, count;
        while (total < buffer.Length && (count = stream.Read(buffer, total, buffer.Length - total)) > 0)
            total += count;
        return total;
    }

    private static uint UInt32(byte[] bytes, int offset)
    {
        return ((uint)bytes[offset] << 24) | ((uint)bytes[offset + 1] << 16) |
            ((uint)bytes[offset + 2] << 8) | bytes[offset + 3];
    }

    private static bool ImageDimensions(byte[] bytes, string kind, out uint width, out uint height)
    {
        width = height = 0;
        if (kind == "png")
        {
            if (bytes.Length < 33 || UInt32(bytes, 0) != 0x89504E47 || UInt32(bytes, 4) != 0x0D0A1A0A ||
                UInt32(bytes, 8) != 13 || UInt32(bytes, 12) != 0x49484452) return false; // IHDR
            width = UInt32(bytes, 16);
            height = UInt32(bytes, 20);
            for (int offset = 8; offset <= bytes.Length - 12;)
            {
                uint size = UInt32(bytes, offset), type = UInt32(bytes, offset + 4);
                if (size > bytes.Length - offset - 12 || type == 0x6163544C || type == 0x6663544C ||
                    type == 0x66644154) return false; // No APNG chunks.
                offset += (int)size + 12;
                if (type == 0x49454E44) return size == 0 && offset == bytes.Length; // IEND
            }
            return false;
        }

        if (bytes.Length < 4 || bytes[0] != 0xFF || bytes[1] != 0xD8) return false;
        for (int offset = 2; offset < bytes.Length - 3;)
        {
            if (bytes[offset++] != 0xFF) return false;
            while (offset < bytes.Length && bytes[offset] == 0xFF) offset++;
            if (offset > bytes.Length - 3) return false;
            int marker = bytes[offset++], length = (bytes[offset] << 8) | bytes[offset + 1];
            if (marker == 0xDA || marker == 0xD9 || length < 2 || length > bytes.Length - offset) return false;
            if ((marker == 0xC0 || marker == 0xC1 || marker == 0xC2) && length >= 8)
            {
                width = (uint)((bytes[offset + 5] << 8) | bytes[offset + 6]);
                height = (uint)((bytes[offset + 3] << 8) | bytes[offset + 4]);
                return true;
            }
            offset += length;
        }
        return false;
    }

    internal bool Has(string marker) { return File.Exists(Path.Combine(directory, marker)); }

    internal void Launch(string viewer)
    {
        using (Process.Start(new ProcessStartInfo(viewer, "\"" + Path.Combine(directory, "request.bcpreview") + "\"")
        {
            UseShellExecute = true,
            WorkingDirectory = Path.GetDirectoryName(viewer)
        })) { }
    }

    private static string EnsureRoot()
    {
        // Keep shell staging independent of Better-Codex and refuse redirected staging folders.
        string roaming = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
        string path = roaming;
        foreach (string name in new[] { "dev.bettercodex.workspace-preview", "requests", "windows" })
        {
            path = Path.Combine(path, name);
            if ((Directory.CreateDirectory(path).Attributes & FileAttributes.ReparsePoint) != 0)
                throw new IOException("Redirected Preview staging directory.");
        }
        return path;
    }

    private static string AssetName(Guid id, string kind)
    {
        // Opaque basename scoped to this request; it is not a digest of the user's file.
        string token = id.ToString("N");
        return "image-" + token + token + "." + kind;
    }

    internal static void Prune()
    {
        var root = EnsureRoot();
        foreach (var dir in new DirectoryInfo(root).EnumerateDirectories())
        {
            Guid id;
            if ((dir.Attributes & FileAttributes.ReparsePoint) == 0 && Guid.TryParseExact(dir.Name, "D", out id) &&
                dir.LastWriteTimeUtc < DateTime.UtcNow.AddDays(-1))
                new PreviewRequest(dir.FullName, null).Dispose();
        }
    }

    public void Dispose()
    {
        try
        {
            Guid id;
            if (!Guid.TryParseExact(Path.GetFileName(directory), "D", out id) ||
                (File.GetAttributes(directory) & FileAttributes.ReparsePoint) != 0) return;
            foreach (var marker in Markers) File.Delete(Path.Combine(directory, marker));
            var root = Path.GetDirectoryName(directory);
            File.Delete(Path.Combine(root, AssetName(id, "png")));
            File.Delete(Path.Combine(root, AssetName(id, "jpg")));
            Directory.Delete(directory);
        }
        catch (IOException) { } // Retry abandoned copies on a later session.
        catch (UnauthorizedAccessException) { }
    }
}
