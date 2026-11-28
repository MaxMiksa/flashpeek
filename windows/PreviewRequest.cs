using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Text;
using System.Web.Script.Serialization;

internal sealed class PreviewRequest : IDisposable
{
    private const int SavePayloadLimit = 6 * PreviewEdit.TextLimit + 128;
    private const int JpegProbeLimit = 128 * 1024;
    private static readonly UTF8Encoding Utf8 = new UTF8Encoding(false, true);
    private static readonly HashSet<string> TextExtensions = new HashSet<string>(
        ("txt text md markdown rst adoc org log csv tsv json jsonc yaml yml toml ini xml sql css scss less " +
         "c h cpp hpp cs java go rs swift kt vue svelte js mjs cjs ts tsx jsx py ps1 psm1 sh bash zsh " +
         "bat cmd html htm svg reg vbs lua pl rb php").Split(' '), StringComparer.OrdinalIgnoreCase);
    private static readonly HashSet<string> TextNames = new HashSet<string>(
        new[] { "readme", "license", "dockerfile", "makefile", ".gitignore", ".gitattributes", ".env.example" },
        StringComparer.OrdinalIgnoreCase);
    private static readonly string[] Markers = { "request.bcpreview", "request.tmp", "preparing", "presented", "ready",
        "ready.tmp", "failed", "open", "closed", "recycle", "recycle.tmp", "blocked", "save.json", "save.tmp",
        "save-result.json", "save-result.tmp", "media.tmp", "cancelled" };
    private const FileAttributes Cloud = FileAttributes.Offline | (FileAttributes)0x00440000; // RecallOnOpen / RecallOnDataAccess
    private const FileAttributes NonFile = FileAttributes.Directory | FileAttributes.Device;

    private readonly string directory;
    private PreviewEdit edit;
    private PreviewImages.Lease image;
    private Dictionary<string, object> metadata;
    private string derivativeKey;
    internal bool Preparing { get; private set; }
    internal bool HasImage { get { return image != null; } }
    private FileSystemWatcher watcher;
    internal readonly string Original;
    private long lastRevision;

    private PreviewRequest(string directory, string original)
    {
        this.directory = directory;
        Original = original;
    }

    internal static bool IsLocalFile(string source)
    {
        if (String.IsNullOrEmpty(source) || source.Length < 4 || source[1] != ':' || source[2] != '\\' ||
            source.IndexOf(':', 2) >= 0 || !String.Equals(Path.GetFullPath(source), source, StringComparison.OrdinalIgnoreCase))
            return false;
        var drive = new DriveInfo(source.Substring(0, 3)).DriveType;
        if (drive != DriveType.Fixed && drive != DriveType.Removable && drive != DriveType.CDRom &&
            drive != DriveType.Ram) return false;
        return (File.GetAttributes(source) & NonFile) == 0;
    }

    private static Dictionary<string, object> Metadata(string source)
    {
        long size = 0;
        try { size = new FileInfo(source).Length; } // metadata only, including cloud placeholders
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        return new Dictionary<string, object> {
            { "name", Path.GetFileName(source) }, { "size", size }, { "openable", false },
            { "zh", CultureInfo.CurrentUICulture.TwoLetterISOLanguageName == "zh" }
        };
    }

    internal static PreviewRequest Stage(string source, string root = null, string worker = null,
        Func<bool> current = null, Action<PreviewRequest> begin = null, Func<bool> publish = null,
        PreviewImages cache = null)
    {
        current = current ?? (() => true);
        if (!current() || !IsLocalFile(source)) return null;
        root = root ?? EnsureRoot();
        var request = NewRequest(root, source, Metadata(source));
        bool staged = false, ownsCache = cache == null;
        cache = cache ?? new PreviewImages(false);
        try
        {
            var data = new Dictionary<string, object>(request.metadata);
            var name = (string)data["name"];
            var ext = Path.GetExtension(name).TrimStart('.').ToLowerInvariant();
            var mode = MediaWorker.Mode(ext);
            string failure;
            Action start = begin == null ? (Action)null : () => {
                if (!current() || publish != null && !publish()) return;
                File.WriteAllBytes(Path.Combine(request.directory, "preparing"), new byte[0]);
                File.WriteAllBytes(request.RequestPath, new byte[0]);
                request.Preparing = true;
                begin(request);
            };
            try
            {
                var attributes = File.GetAttributes(source);
                if ((attributes & Cloud) != 0) failure = "cloud-only";
                else if ((attributes & NonFile) != 0 || PreviewEdit.IsRedirected(source)) failure = "file-unavailable";
                else if (mode == null && !TextExtensions.Contains(ext) && !TextNames.Contains(name))
                    failure = "unsupported-type";
                else
                {
                    var share = mode != null ? FileShare.Read : FileShare.ReadWrite | FileShare.Delete;
                    using (var stream = new FileStream(source, FileMode.Open, FileAccess.Read, share))
                    {
                        data["size"] = request.metadata["size"] = stream.Length;
                        if (!current()) return null;
                        if (!PreviewEdit.IsLocalHandle(stream, source)) failure = "file-unavailable";
                        else if (mode != null)
                            failure = request.PrepareImage(stream, root, worker, mode, cache, current, start, data);
                        else
                            failure = ReadText(stream, stream.Length, source, name, ext, data, out request.edit) ? null : "invalid-text";
                    }
                }
            }
            catch (Exception error)
            {
                if (!(error is IOException || error is UnauthorizedAccessException ||
                      error is System.ComponentModel.Win32Exception || error is InvalidOperationException)) throw;
                failure = mode != null ? MediaWorker.Failure(mode) : "file-unavailable";
            }

            if (failure != null)
            {
                string failureKind = failure == "unsupported-type" ? "unsupported" :
                    failure == "too-large" || failure == "too-many-pixels" || failure == "cloud-only" ? "limit" : "failed";
                data = request.Notice(failureKind, failure);
            }
            staged = request.Publish(data, () => current() && (publish == null || publish()) && current());
            if (staged && request.derivativeKey != null && request.image != null)
                cache.Remember(root, request.derivativeKey, request.image, data);
            return staged ? request : null;
        }
        finally
        {
            if (!staged)
            {
                try { request.Cancel(); }
                finally { request.Dispose(); }
            }
            if (ownsCache) cache.Dispose();
        }
    }

    private string PrepareImage(FileStream source, string root, string worker, string mode,
        PreviewImages cache, Func<bool> current, Action start, Dictionary<string, object> data)
    {
        long size = source.Length;
        bool video = mode == "poster";
        if (!video && size > MediaWorker.SourceByteLimit) return "too-large";
        if (video && size < 12) return "media-failed";
        bool derivative = true;
        string kind = MediaWorker.OutputKind(mode);
        if (mode == "jpeg" || mode == "png")
        {
            uint width, height;
            bool exif, animated;
            bool valid = ImageDimensions(source, size, kind, current, out width, out height, out exif, out animated);
            if (animated) return "unsupported-type";
            if (valid && width != 0 && height != 0)
            {
                if (!MediaWorker.WithinSourcePixels(mode, width, height)) return "too-many-pixels";
                data["width"] = width;
                data["height"] = height;
                derivative = size > PreviewImages.ByteLimit || width > 2048 || height > 2048 || width * height > 3000000 || exif;
            }
            // A JPEG with a long metadata prefix may put its first frame
            // beyond the probe. Let the worker validate it before staging.
            else if (mode != "jpeg" || size <= JpegProbeLimit) return "invalid-image";
        }
        if (!current()) return "file-unavailable";

        source.Position = 0;
        if (derivative)
        {
            // For bounded stills, hash the source to skip the worker on a repeated selection.
            // Do not read entire MP4s for hashing; only their staged poster bytes are keyed.
            string key = video ? null : mode + ":" + cache.Digest(source);
            image = cache.Find(root, key, data);
            if (image == null)
            {
                string temp = Path.Combine(directory, "media.tmp");
                string failure = MediaWorker.Prepare(worker, mode,
                    Original, temp, () => {
                        if (current()) return true;
                        Cancel();
                        return false;
                    }, data, start);
                if (failure != null) return failure;
                if (!current()) return "file-unavailable";
                image = cache.Stage(root, kind, null, temp);
                derivativeKey = key;
            }
        }
        else
        {
            var bytes = new byte[(int)size];
            if (Read(source, bytes) != bytes.Length || source.Length != size) return "invalid-image";
            image = cache.Stage(root, kind, bytes, null);
        }
        data["image"] = image.Name;
        return null;
    }

    private string RequestPath { get { return Path.Combine(directory, "request.bcpreview"); } }

    private static PreviewRequest NewRequest(string root, string source, Dictionary<string, object> metadata)
    {
        if (PreviewEdit.IsRedirected(Directory.CreateDirectory(root).FullName))
            throw new IOException("Redirected Preview staging directory.");
        var directory = Path.Combine(root, Guid.NewGuid().ToString("D"));
        Directory.CreateDirectory(directory);
        return new PreviewRequest(directory, source) { metadata = metadata };
    }

    private Dictionary<string, object> Notice(string kind, string code)
    {
        edit = null;
        if (image != null) { image.Dispose(); image = null; }
        return new Dictionary<string, object>(metadata) { { "notice", new { kind, code } } };
    }

    internal PreviewRequest ImageFailure(Func<bool> current)
    {
        var request = NewRequest(Path.GetDirectoryName(directory), Original, metadata);
        bool staged = false;
        try
        {
            string code = MediaWorker.Failure(MediaWorker.Mode(Path.GetExtension(Original).TrimStart('.').ToLowerInvariant()));
            staged = request.Publish(request.Notice("failed", code), current);
            return staged ? request : null;
        }
        finally { if (!staged) request.Dispose(); }
    }

    private bool Publish(Dictionary<string, object> data, Func<bool> current)
    {
        if (!current()) return false;
        string temp = Path.Combine(directory, "request.tmp");
        File.WriteAllText(temp, new JavaScriptSerializer().Serialize(data), Utf8);
        if (!current()) return false;
        if (Preparing) File.Replace(temp, RequestPath, null);
        else File.Move(temp, RequestPath);
        return true;
    }

    internal void Cancel()
    {
        if (!Preparing) return;
        string marker = Path.Combine(directory, "cancelled");
        if (!File.Exists(marker))
            using (new FileStream(marker, FileMode.CreateNew, FileAccess.Write, FileShare.Read | FileShare.Delete)) { }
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

    internal static bool ImageDimensions(Stream stream, long length, string kind, Func<bool> current,
        out uint width, out uint height, out bool exif, out bool animated)
    {
        width = height = 0;
        exif = animated = false;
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
                if (size > length - offset - 12) return false;
                if (type == 0x6163544C || type == 0x6663544C || type == 0x66644154)
                { animated = true; return false; }
                offset += (int)size + 12;
                if (type == 0x49454E44) return size == 0 && offset == length; // IEND
            }
            return false;
        }

        if (stream.ReadByte() != 0xFF || stream.ReadByte() != 0xD8) return false;
        while (stream.Position <= Math.Min(length, JpegProbeLimit) - 4 && current())
        {
            if (stream.ReadByte() != 0xFF) return false;
            int marker;
            do { marker = stream.ReadByte(); } while (marker == 0xFF);
            long start = stream.Position;
            if (marker < 0 || marker == 0xD9) return false;
            if (marker == 0xDA) return width != 0 && height != 0;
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
        // A long metadata prefix can hide EXIF beyond the header scan; only
        // the worker may stage this JPEG if we haven't reached the scan data.
        exif = true;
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
        return !Has("closed") && !Has("open") && !Has("failed") && !Has("cancelled") && info.Exists && info.Length == 10 &&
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

    internal uint RecyclePid()
    {
        string marker = Path.Combine(directory, "recycle");
        var info = new FileInfo(marker);
        if (!info.Exists || info.Length < 1 || info.Length > 10 ||
            (info.Attributes & FileAttributes.ReparsePoint) != 0) return 0;
        using (var stream = new FileStream(marker, FileMode.Open, FileAccess.Read, FileShare.Read | FileShare.Delete))
        {
            var bytes = new byte[11];
            int count = Read(stream, bytes);
            uint pid;
            return count > 0 && count <= 10 && uint.TryParse(Encoding.ASCII.GetString(bytes, 0, count),
                NumberStyles.None, CultureInfo.InvariantCulture, out pid) ? pid : 0;
        }
    }

    internal static void Prune()
    {
        var root = EnsureRoot();
        var cutoff = DateTime.UtcNow.AddDays(-1);
        foreach (var entry in new DirectoryInfo(root).EnumerateFileSystemInfos())
        {
            if ((entry.Attributes & FileAttributes.ReparsePoint) != 0 || entry.LastWriteTimeUtc >= cutoff) continue;
            Guid id;
            if (entry is DirectoryInfo && Guid.TryParseExact(entry.Name, "D", out id))
                new PreviewRequest(entry.FullName, null).Dispose();
            else if (entry is FileInfo && PreviewImages.NamePattern.IsMatch(entry.Name)) entry.Delete();
        }
    }

    public void Dispose()
    {
        if (watcher != null) { watcher.Dispose(); watcher = null; }
        if (image != null) { image.Dispose(); image = null; }
        try
        {
            Guid id;
            if (!Guid.TryParseExact(Path.GetFileName(directory), "D", out id) ||
                (File.GetAttributes(directory) & FileAttributes.ReparsePoint) != 0) return;
            foreach (var marker in Markers) File.Delete(Path.Combine(directory, marker));
            Directory.Delete(directory);
        }
        catch (IOException) { } // Retry abandoned copies on a later session.
        catch (UnauthorizedAccessException) { }
    }
}
