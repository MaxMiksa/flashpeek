using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Text;
using System.Web.Script.Serialization;

internal sealed class PreviewRequest : IDisposable
{
    private const int ImageLimit = 12 * 1024 * 1024, SavePayloadLimit = 6 * PreviewEdit.TextLimit + 128;
    private static readonly UTF8Encoding Utf8 = new UTF8Encoding(false, true);
    private static readonly HashSet<string> TextExtensions = new HashSet<string>(
        ("txt text md markdown rst adoc org log csv tsv json jsonc yaml yml toml ini xml sql css scss less " +
         "c h cpp hpp cs java go rs swift kt vue svelte js mjs cjs ts tsx jsx py ps1 psm1 sh bash zsh " +
         "bat cmd html htm svg reg vbs lua pl rb php").Split(' '), StringComparer.OrdinalIgnoreCase);
    private static readonly HashSet<string> TextNames = new HashSet<string>(
        new[] { "readme", "license", "dockerfile", "makefile", ".gitignore", ".gitattributes", ".env.example" },
        StringComparer.OrdinalIgnoreCase);
    private static readonly string[] Markers = { "request.bcpreview", "request.tmp", "preparing", "ready", "ready.tmp", "failed", "open", "closed",
        "recycle", "blocked", "save.json", "save.tmp", "save-result.json", "save-result.tmp", "media.tmp" };

    private readonly string directory;
    private PreviewEdit edit;
    private FileSystemWatcher watcher;
    internal readonly string Original;
    private long lastRevision;

    private PreviewRequest(string directory, string original)
    {
        this.directory = directory;
        Original = original;
    }

    internal static PreviewRequest Stage(string source, string root = null, string worker = null,
        Func<bool> current = null, Action<PreviewRequest> begin = null, Func<bool> publish = null)
    {
        current = current ?? (() => true);
        if (String.IsNullOrEmpty(source) || source.Length < 4 || source[1] != ':' || source[2] != '\\')
            return null;
        var drive = new DriveInfo(source.Substring(0, 3)).DriveType;
        if (drive != DriveType.Fixed && drive != DriveType.Removable && drive != DriveType.CDRom &&
            drive != DriveType.Ram) return null;

        var name = Path.GetFileName(source);
        if (name.Length == 0 || name.Length > 255) return null;
        var ext = Path.GetExtension(name).TrimStart('.').ToLowerInvariant();
        var imageKind = ext == "png" ? "png" : ext == "jpg" || ext == "jpeg" ? "jpg" : null;
        bool video = ext == "mp4";
        if (video ? worker == null : imageKind == null && !TextExtensions.Contains(ext) && !TextNames.Contains(name))
            return null;

        const FileAttributes skip = FileAttributes.Directory | FileAttributes.Device | FileAttributes.Offline |
            (FileAttributes)0x00440000; // RecallOnOpen / RecallOnDataAccess
        if (!current() || (File.GetAttributes(source) & skip) != 0) return null;

        var id = Guid.NewGuid();
        root = root ?? EnsureRoot();
        var directory = Path.Combine(root, id.ToString("D"));
        Directory.CreateDirectory(directory);
        var request = new PreviewRequest(directory, source);
        var requestPath = Path.Combine(directory, "request.bcpreview");
        bool staged = false, starting = false;
        Action start = begin == null ? (Action)null : () => {
            if (!current() || publish != null && !publish()) return;
            // NSH delivers an existing file at cold start. A zero-byte placeholder grants
            // no UI; the complete payload is published by an atomic rename.
            File.WriteAllBytes(Path.Combine(directory, "preparing"), new byte[0]);
            File.WriteAllBytes(requestPath, new byte[0]);
            begin(request);
            starting = true;
        };
        try
        {
            var data = new Dictionary<string, object> {
                { "name", name }, { "openable", false },
                { "zh", CultureInfo.CurrentUICulture.TwoLetterISOLanguageName == "zh" }
            };
            byte[] image = null;
            bool derivative = false;
            PreviewEdit edit = null;
            var share = imageKind != null ? FileShare.Read : FileShare.ReadWrite | FileShare.Delete;
            using (var stream = new FileStream(source, FileMode.Open, FileAccess.Read, share))
            {
                long size = stream.Length;
                data["size"] = size;
                if (!current()) return null;
                if (video)
                {
                    if (size < 12) return null;
                    derivative = true;
                    imageKind = "png";
                }
                else if (imageKind == null)
                {
                    if (start != null) start();
                    if (!ReadText(stream, size, source, name, ext, data, out edit)) return null;
                }
                else
                {
                    if (size == 0 || size > ImageLimit) return null;
                    uint width, height;
                    bool exif;
                    if (!ImageDimensions(stream, size, imageKind, current, out width, out height, out exif) ||
                        width == 0 || height == 0 || width > 8192 || height > 8192 || width * height > 12000000)
                        return null;
                    data["width"] = width;
                    data["height"] = height;
                    derivative = worker != null && (width > 2048 || height > 2048 || width * height > 3000000 || exif);
                    if (!derivative)
                    {
                        stream.Position = 0;
                        image = new byte[(int)size];
                        if (Read(stream, image) != image.Length || stream.Length != size) return null;
                    }
                }
            }
            if (!current()) return null;
            if (imageKind != null)
            {
                string asset = AssetName(id, imageKind);
                string output = Path.Combine(root, asset);
                if (derivative)
                {
                    string temp = Path.Combine(directory, "media.tmp");
                    if (!MediaWorker.TryPrepare(worker, video ? "poster" : imageKind == "jpg" ? "jpeg" : "png",
                        source, temp, current, data, start)) return null;
                    File.Move(temp, output);
                }
                else File.WriteAllBytes(output, image);
                data["image"] = asset;
            }
            if (!current() || publish != null && !publish()) return null;
            request.edit = edit;
            string payload = new JavaScriptSerializer().Serialize(data);
            if (!starting) File.WriteAllText(requestPath, payload, Utf8);
            else
            {
                var temp = Path.Combine(directory, "request.tmp");
                File.WriteAllText(temp, payload, Utf8);
                if (!current() || publish != null && !publish()) return null;
                File.Replace(temp, requestPath, null);
            }
            staged = true;
            return request;
        }
        finally { if (!staged) request.Dispose(); }
    }

    private static bool ReadText(FileStream stream, long size, string path, string name, string ext,
        Dictionary<string, object> data, out PreviewEdit edit)
    {
        edit = null;
        var bytes = new byte[(int)Math.Min(size, PreviewEdit.TextLimit)];
        int count = Read(stream, bytes);
        bool truncated = size != count || stream.Length != count;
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
        var source = new string(chars, 0, length);
        var lines = source.Replace("\r\n", "\n").Replace('\r', '\n').Split('\n');
        int lineCount = Math.Min(lines.Length, PreviewEdit.LineLimit);
        truncated |= lines.Length > lineCount;
        for (int i = 0; i < lineCount; i++)
        {
            if (lines[i].Length <= PreviewEdit.ColumnLimit) continue;
            int limit = PreviewEdit.ColumnLimit;
            lines[i] = lines[i].Substring(0, Char.IsHighSurrogate(lines[i][limit - 1]) ? limit - 1 : limit);
            truncated = true;
        }
        data["ext"] = ext;
        data["truncated"] = truncated;
        data["body"] = String.Join("\n", lines, 0, lineCount);
        var mode = PreviewEdit.Mode(name, ext);
        if (!truncated && mode != null && (edit = PreviewEdit.TryCreate(path, stream, bytes, source, bom != 0)) != null)
        {
            if (mode == "manual") data["saveMode"] = "manual";
            else data["editable"] = true;
        }
        return true;
    }

    internal static int Read(Stream stream, byte[] buffer, int length = -1)
    {
        if (length < 0) length = buffer.Length;
        int total = 0, count;
        while (total < length && (count = stream.Read(buffer, total, length - total)) > 0)
            total += count;
        return total;
    }

    private static uint UInt32(byte[] bytes, int offset)
    {
        return ((uint)bytes[offset] << 24) | ((uint)bytes[offset + 1] << 16) |
            ((uint)bytes[offset + 2] << 8) | bytes[offset + 3];
    }

    private static bool ImageDimensions(Stream stream, long length, string kind, Func<bool> current,
        out uint width, out uint height, out bool exif)
    {
        width = height = 0;
        exif = false;
        var bytes = new byte[33];
        if (kind == "png")
        {
            if (Read(stream, bytes) != bytes.Length || UInt32(bytes, 0) != 0x89504E47 || UInt32(bytes, 4) != 0x0D0A1A0A ||
                UInt32(bytes, 8) != 13 || UInt32(bytes, 12) != 0x49484452) return false; // IHDR
            width = UInt32(bytes, 16);
            height = UInt32(bytes, 20);
            long offset = 33;
            for (int chunks = 0; chunks < 16384 && offset <= length - 12 && current(); chunks++)
            {
                stream.Position = offset;
                if (Read(stream, bytes, 8) != 8) return false;
                uint size = UInt32(bytes, 0), type = UInt32(bytes, 4);
                if (size > length - offset - 12 || type == 0x6163544C || type == 0x6663544C ||
                    type == 0x66644154) return false; // No APNG chunks.
                offset += (int)size + 12;
                if (type == 0x49454E44) return size == 0 && offset == length; // IEND
            }
            return false;
        }

        if (stream.ReadByte() != 0xFF || stream.ReadByte() != 0xD8) return false;
        while (stream.Position <= Math.Min(length, 128 * 1024) - 4 && current())
        {
            if (stream.ReadByte() != 0xFF) return false;
            int marker;
            do { marker = stream.ReadByte(); } while (marker == 0xFF);
            long start = stream.Position;
            if (marker < 0 || marker == 0xDA || marker == 0xD9) return width != 0 && height != 0;
            if (Read(stream, bytes, 2) != 2) return false;
            int segment = (bytes[0] << 8) | bytes[1];
            if (segment < 2 || segment > length - start) return false;
            if (marker == 0xE1 && !exif && segment >= 8 && Read(stream, bytes, 6) == 6)
                exif = bytes[0] == 'E' && bytes[1] == 'x' && bytes[2] == 'i' && bytes[3] == 'f' &&
                    bytes[4] == 0 && bytes[5] == 0;
            if ((marker == 0xC0 || marker == 0xC1 || marker == 0xC2) && segment >= 8)
            {
                if (Read(stream, bytes, 5) != 5) return false;
                width = (uint)((bytes[3] << 8) | bytes[4]);
                height = (uint)((bytes[1] << 8) | bytes[2]);
            }
            stream.Position = start + segment;
        }
        return width != 0 && height != 0;
    }

    internal bool Has(string marker) { return File.Exists(Path.Combine(directory, marker)); }

    internal void Watch(Action changed)
    {
        watcher = new FileSystemWatcher(directory) { NotifyFilter = NotifyFilters.FileName };
        watcher.Created += (sender, entry) => changed();
        watcher.Renamed += (sender, entry) => changed();
        watcher.EnableRaisingEvents = true;
    }

    internal void CheckSave()
    {
        if (edit == null) return;
        string payload = Path.Combine(directory, "save.json");
        if (!File.Exists(payload)) return;
        var serializer = new JavaScriptSerializer { MaxJsonLength = SavePayloadLimit, RecursionLimit = 4 };
        Dictionary<string, object> data;
        try
        {
            if ((File.GetAttributes(payload) & FileAttributes.ReparsePoint) != 0) return;
            using (var stream = new FileStream(payload, FileMode.Open, FileAccess.Read, FileShare.Read | FileShare.Delete))
            {
                if (stream.Length > SavePayloadLimit) return;
                var bytes = new byte[(int)stream.Length];
                if (Read(stream, bytes) != bytes.Length || stream.Length != bytes.Length) return;
                data = serializer.Deserialize<Dictionary<string, object>>(Utf8.GetString(bytes));
            }
        }
        catch (ArgumentException) { return; }
        catch (InvalidOperationException) { return; }
        finally { File.Delete(payload); }

        object number, value;
        if (data == null || data.Count != 2 || !data.TryGetValue("revision", out number) ||
            (!(number is int) && !(number is long)) || !data.TryGetValue("body", out value) || !(value is string)) return;
        long revision = Convert.ToInt64(number);
        if (revision <= lastRevision || revision > 9007199254740991L) return;
        lastRevision = revision;
        var status = Has("closed") || Has("open") || Has("failed") ? "conflict" : edit.Save((string)value);
        var result = Path.Combine(directory, "save-result.json");
        var temporary = Path.Combine(directory, "save-result.tmp");
        File.Delete(temporary);
        using (var stream = new FileStream(temporary, FileMode.CreateNew, FileAccess.Write, FileShare.None))
        {
            var bytes = Utf8.GetBytes(serializer.Serialize(new { revision, status }));
            stream.Write(bytes, 0, bytes.Length);
        }
        if (File.Exists(result)) File.Replace(temporary, result, null);
        else File.Move(temporary, result);
    }

    internal bool CanDismiss()
    {
        string ready = Path.Combine(directory, "ready");
        var info = new FileInfo(ready);
        return !Has("closed") && !Has("open") && !Has("failed") && info.Exists && info.Length == 10 &&
            File.ReadAllText(ready) == "dismiss-v1";
    }

    internal void Launch(string viewer, bool dismiss = false, bool space = false)
    {
        string request = Path.Combine(directory, "request.bcpreview");
        string command = "\"" + (dismiss ? "--dismiss-preview=" : "") + request + "\"" +
            (dismiss && space ? " --space" : "");
        using (Process.Start(new ProcessStartInfo(viewer, command)
        {
            UseShellExecute = false,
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
        if (watcher != null) { watcher.Dispose(); watcher = null; }
        try
        {
            Guid id;
            if (!Guid.TryParseExact(Path.GetFileName(directory), "D", out id) ||
                (File.GetAttributes(directory) & FileAttributes.ReparsePoint) != 0) return;
            foreach (var marker in Markers) File.Delete(Path.Combine(directory, marker));
            File.Delete(Path.Combine(directory, "presented"));
            var root = Path.GetDirectoryName(directory);
            File.Delete(Path.Combine(root, AssetName(id, "png")));
            File.Delete(Path.Combine(root, AssetName(id, "jpg")));
            Directory.Delete(directory);
        }
        catch (IOException) { } // Retry abandoned copies on a later session.
        catch (UnauthorizedAccessException) { }
    }
}
