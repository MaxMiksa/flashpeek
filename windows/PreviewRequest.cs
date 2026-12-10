using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;

internal sealed partial class PreviewRequest : IDisposable
{
    private const int SavePayloadLimit = 6 * PreviewEdit.TextLimit + 128;
    private const int JpegProbeLimit = 128 * 1024;
    internal const string LeaseDirectoryName = "leases";
    private static readonly UTF8Encoding Utf8 = new UTF8Encoding(false, true);
    private static readonly HashSet<string> TextExtensions = new HashSet<string>(
        ("txt text md markdown rst adoc org log csv tsv json jsonc jsonl yaml yml toml ini xml sql css scss less " +
         "c h cpp hpp cs java go rs swift kt vue svelte js mjs cjs ts tsx jsx py ps1 psm1 sh bash zsh " +
         "bat cmd html htm svg reg vbs lua pl rb php").Split(' '), StringComparer.OrdinalIgnoreCase);
    private static readonly HashSet<string> TextNames = new HashSet<string>(
        new[] { "readme", "license", "dockerfile", "makefile", ".gitignore", ".gitattributes", ".env.example" },
        StringComparer.OrdinalIgnoreCase);
    private static readonly string[] Markers = { "source.txt", "notebook.json", "media-cover.jpg", "request.previewreq", "request.tmp", "preparing",
        "focus-offer", "focus-ready", "presented", "ready",
        "ready.tmp", "failed", "open", "locate", "closed", "recycle", "recycle.tmp", "blocked", "save.json", "save.tmp", "save.work",
        "save-result.json", "save-result.tmp", "media.tmp", "visual.gif", "visual.webp", "visual-copy.tmp",
        "navigate.json", "navigate.tmp", "navigate-result.json", "navigate-result.tmp",
        "child-open.json", "child-open.tmp", "child-open-result.json", "child-open-result.tmp",
        "reload.json", "reload.tmp", "reload-result.json", "reload-result.tmp",
        "source-change-result.json", "source-change-result.tmp",
        "text-chunk.json", "text-chunk.tmp", "text-chunk-result.json", "text-chunk-result.tmp",
        "video-frame.json", "video-frame.tmp", FrameWork, "video-frame-result.json", "video-frame-result.tmp",
        "pinned", "pinned.tmp", "isolated", "office-image-input.tmp", "office-image-output.tmp" };
    internal const FileAttributes Cloud = FileAttributes.Offline | (FileAttributes)0x00440000; // RecallOnOpen / RecallOnDataAccess
    private const FileAttributes NonFile = FileAttributes.Directory | FileAttributes.Device;

    private readonly string directory;
    private FileStream directoryLease;
    private PreviewEdit edit;
    private PreviewImages.Lease image;
    private Dictionary<string, object> metadata;
    private bool HasPreviewNotice { get; set; }
    private PreviewImages.Key? derivativeKey;
    private PreviewImages.DiskKey diskDerivative;
    private PreviewImages.Lease derivativeAsset;
    private Dictionary<string, object> derivativeData;
    internal bool Preparing { get; private set; }
    internal bool HasImage { get { return image != null; } }
    private FileSystemWatcher watcher;
    internal readonly string Original;
    private long lastRevision;
    private bool openDefault;

    private PreviewRequest(string directory, string original, FileStream lease)
    {
        this.directory = directory;
        directoryLease = lease;
        Original = original;
    }

    internal static bool IsLocalTarget(string source)
    {
        return IsLocalPath(source) && (File.GetAttributes(source) & FileAttributes.Device) == 0;
    }

    internal static bool IsLocalPath(string source)
    {
        if (String.IsNullOrEmpty(source) || source.Length < 3 || source[1] != ':' || source[2] != '\\' ||
            source.IndexOf(':', 2) >= 0 || !String.Equals(Path.GetFullPath(source), source, StringComparison.OrdinalIgnoreCase))
            return false;
        var drive = new DriveInfo(source.Substring(0, 3)).DriveType;
        return drive == DriveType.Fixed || drive == DriveType.Removable || drive == DriveType.CDRom ||
            drive == DriveType.Ram;
    }

    private static Dictionary<string, object> Metadata(string source, string language)
    {
        return new Dictionary<string, object> {
            { "name", Path.GetFileName(source) == "" ? Path.GetPathRoot(source).TrimEnd('\\') : Path.GetFileName(source) },
            { "size", 0L }, { "openable", false },
            { "zh", (language ?? CultureInfo.CurrentUICulture.TwoLetterISOLanguageName) == "zh" }
        };
    }

    private static readonly int FileActionHost = CurrentProcessId();
    private static int CurrentProcessId()
    {
        using (var process = Process.GetCurrentProcess()) return process.Id;
    }

    internal static PreviewRequest Stage(string source, string root = null, string worker = null,
        Func<bool> current = null, Action<PreviewRequest> begin = null, Func<bool> publish = null,
        PreviewImages cache = null, WaitHandle[] cancellationSignals = null,
        bool readOnly = false, string language = null, bool strictAccess = false, bool cliActions = false,
        string preferencesPath = null, string archiveName = null, bool sessionParts = false,
        ShellPreviewSelection explorerSelection = null, bool switchingSelection = false,
        PreviewLinkedFile.Identity expectedLinkedSource = null, PreviewLinkedFile.DirectoryIdentity linkedScope = null)
    {
        current = current ?? (() => true);
        if (!current() || !IsLocalPath(source)) return null;
        bool knownLink = expectedLinkedSource != null || linkedScope != null;
        using (var linked = knownLink ? PreviewLinkedFile.TryOpen(source, expectedLinkedSource, linkedScope) : null)
        {
            if (knownLink && linked == null) return null;
            return StageCore(source, root, worker, current, begin, publish, cache, cancellationSignals, readOnly, language,
                strictAccess, cliActions, preferencesPath, archiveName, sessionParts, explorerSelection, switchingSelection, linked);
        }
    }

    private static PreviewRequest StageCore(string source, string root, string worker, Func<bool> current,
        Action<PreviewRequest> begin, Func<bool> publish, PreviewImages cache, WaitHandle[] cancellationSignals,
        bool readOnly, string language, bool strictAccess, bool cliActions, string preferencesPath, string archiveName,
        bool sessionParts, ShellPreviewSelection explorerSelection, bool switchingSelection, PreviewLinkedFile linkedInput)
    {
        FileAttributes initial = 0;
        bool inaccessible = false;
        try { initial = linkedInput == null ? File.GetAttributes(source) : linkedInput.Version.Attributes; }
        catch (FileNotFoundException) { return null; }
        catch (DirectoryNotFoundException) { return null; }
        catch (IOException) { if (strictAccess) throw; inaccessible = true; }
        catch (UnauthorizedAccessException) { if (strictAccess) throw; inaccessible = true; }
        bool folder = (initial & FileAttributes.Directory) != 0;
        if (explorerSelection != null && (folder || archiveName != null || explorerSelection.Count < 2 ||
            explorerSelection.IndexOf(source) < 0)) return null;
        if (switchingSelection && (inaccessible || (initial & (Cloud | NonFile | FileAttributes.ReparsePoint)) != 0)) return null;
        if (folder && source.Length > 3) source = source.TrimEnd('\\');
        root = root ?? EnsureRoot();
        var request = NewRequest(root, source, Metadata(source, language));
        request.ExplorerSelection = explorerSelection;
        if (archiveName == null)
        {
            request.metadata["fileActionHost"] = FileActionHost;
            request.metadata["locatable"] = true;
        }
        request.offerParts = sessionParts && archiveName == null;
        if (archiveName != null) request.metadata["name"] = archiveName;
        request.readOnlyRequested = readOnly;
        request.strictAccessRequested = strictAccess;
        request.cliActionsRequested = cliActions;
        bool staged = false, ownsCache = cache == null;
        bool pdf = !folder && String.Equals(Path.GetExtension(source), ".pdf", StringComparison.OrdinalIgnoreCase);
        try
        {
            var data = new Dictionary<string, object>(request.metadata);
            var name = (string)data["name"];
            var ext = Path.GetExtension(name).TrimStart('.').ToLowerInvariant();
            var mode = MediaWorker.Mode(ext);
            var playback = MediaWorker.PlaybackKind(ext);
            bool zip = ext == "zip";
            bool archive = PreviewOverview.IsArchive(ext);
            bool graphviz = archiveName == null && IsGraphviz(ext);
            bool sqlite = archiveName == null && PreviewSqlite.Supports(ext);
            bool notebook = archiveName == null && ext == "ipynb";
            bool office = PreviewOffice.Supports(ext), readingCatalog = false;
            if (cache == null && (mode != null || playback != null || office && (ext == "pptx" || worker != null)))
                cache = new PreviewImages(pdf);
            string failure;
            Action start = begin == null ? (Action)null : () => {
                if (request.Preparing || !current() || publish != null && !publish()) return;
                File.WriteAllBytes(Path.Combine(request.directory, "preparing"), new byte[0]);
                File.WriteAllBytes(request.RequestPath, new byte[0]);
                request.Preparing = true;
                begin(request);
            };
            try
            {
                if (inaccessible) throw new UnauthorizedAccessException();
                var attributes = initial;
                bool readOnlyLane = mode != null || archive || office || sqlite || notebook || graphviz || playback != null;
                bool unsupported = !readOnlyLane && !TextExtensions.Contains(ext) && !TextNames.Contains(name);
                const FileAttributes unsafeLeaf = FileAttributes.Device | FileAttributes.ReparsePoint;
                bool redirected = linkedInput != null || (attributes & (Cloud | unsafeLeaf)) == 0 && PreviewEdit.IsRedirected(source);
                if ((attributes & Cloud) != 0) failure = "cloud-only";
                else if ((attributes & unsafeLeaf) != 0 || (folder && redirected)) failure = "file-unavailable";
                else if (folder)
                {
                    if (request.offerParts) request.StageSessionFolder(source, data, current);
                    else request.StageFolder(source, data, current);
                    data["openable"] = true;
                    data["locatable"] = false; // Opening a folder already navigates to it.
                    failure = null;
                }
                else if ((attributes & NonFile) != 0) failure = "file-unavailable";
                else if (mode == "font" && !PreviewPreferences.FontEnabled(preferencesPath)) failure = "font-preview-disabled";
                else if (unsupported && !strictAccess && !cliActions && !redirected)
                    failure = "unsupported-type";
                else
                {
                    var editMode = readOnlyLane || unsupported ? null : PreviewEdit.Mode(name, ext);
                    bool permitEdit = !redirected && !readOnly && editMode != null;
                    bool writable = false;
                    using (var pins = redirected ? null : PreviewOverview.PinParents(source))
                    using (var discovered = redirected && linkedInput == null ? PreviewLinkedFile.TryOpen(source) : null)
                    using (var direct = redirected ? null :
                        readOnlyLane ? PreviewLinkedFile.OpenLocal(source, FileAccess.Read, FileShare.Read) :
                            PreviewEdit.OpenText(source, permitEdit, out writable))
                    {
                        if (!current()) return null;
                        var linked = linkedInput ?? discovered;
                        var stream = linked != null ? linked.Stream : direct;
                        string decoderPath = linked != null ? linked.ResolvedPath : source;
                        var version = linked != null ? linked.Version : default(PreviewEdit.Version);
                        bool safe = linked != null || (direct != null && PreviewEdit.IsLocalHandle(direct, source, out version));
                        if (safe)
                        {
                            data["size"] = request.metadata["size"] = version.Length;
                            if (archiveName == null)
                            {
                                request.sourceVersion = version;
                                request.linkedSource = linked == null ? null : linked.Source;
                            }
                            if (linked != null)
                            {
                                data["readOnlyReason"] = "directory-link";
                                data["readOnly"] = new { readOnlyReason = "directory-link" };
                            }
                        }
                        if (!safe) failure = "file-unavailable";
                        else if (unsupported) failure = "unsupported-type";
                        else if (graphviz) failure = StageGraphviz(stream, version.Length, ext, data);
                        else if (notebook)
                        {
                            // Stage the same immutable input as a v1 host. Never use the text/edit lane.
                            failure = version.Length > 4 * 1024 * 1024 ? "notebook-limit" : null;
                            if (failure == null)
                            {
                                using (var target = new FileStream(Path.Combine(request.directory, "notebook.json"),
                                    FileMode.CreateNew, FileAccess.Write, FileShare.None))
                                    stream.CopyTo(target);
                                data["notebook"] = true;
                            }
                        }
                        else if (sqlite)
                            failure = request.StageSqlite(stream, decoderPath, version, data, current);
                        else if (archive)
                        {
                            readingCatalog = !zip;
                            failure = request.StageArchive(stream, decoderPath, ext, worker, version, data, current, archiveName != null);
                        }
                        else if (office)
                        {
                            readingCatalog = true;
                            var first = request.offerParts && (ext == "docx" || ext == "xlsx" || ext == "pptx")
                                ? new PreviewOffice.Window(1, true) : null;
                            var projection = first;
                            if (ext == "pptx")
                                projection = request.PrepareFirstSlide(first, stream, version, root, cache, current, start);
                            failure = request.ReadOfficeWindow(stream, ext, (bool)data["zh"], current, data,
                                worker, cache, cancellationSignals, request.officeImages, projection);
                            if (failure == null && first != null && first.Names.Count > 0)
                            {
                                string lane = ext == "pptx" ? "office-slide" : ext == "xlsx" ? "office-sheet" : "office-doc";
                                request.officePart = new OfficePartSession { Ext = ext, Lane = lane, Count = first.Names.Count,
                                    Worker = worker, Version = version, Zh = (bool)data["zh"], Catalog = first.Catalog };
                                data["officeParts"] = new { kind = ext, names = first.Names.ToArray(), count = first.Names.Count, more = first.More };
                                request.OfferSessionParts(data, "office", new[] { lane });
                            }
                        }
                        else if (playback != null)
                        {
                            failure = request.PreparePlayback(root, cache, stream, decoderPath, version, worker, ext,
                                playback, current, data, cancellationSignals, forceCopy: archiveName != null, started: start);
                        }
                        else if (mode != null)
                        {
                            failure = request.PrepareImage(stream, decoderPath, root, worker, mode, version, cache, current,
                                mode == "raw" || mode == "font" ? null : start,
                                data, cancellationSignals);
                            if (failure == null && pdf)
                            {
                                data["page"] = 1;
                                bool textAvailable = worker != null && File.Exists(worker);
                                if (textAvailable) { data["pdfText"] = true; data["pdfTextPage"] = true; }
                                request.pdf = new PdfSession { Worker = textAvailable ? worker : null, Version = version,
                                    Change = PreviewImages.ChangeTime(stream), Cache = cache, OwnsCache = ownsCache,
                                    Count = (int)data["pageCount"] };
                                ownsCache = false;
                            }
                        }
                        else
                        {
                            failure = request.ReadText(stream, version.Length, source, ext,
                                editMode, readOnly, writable, redirected,
                                version, data, out request.edit, out request.textPaging) ? null : "invalid-text";
                        }
                        if (safe && cliActions && !redirected && PreviewCli.CanOpenDefault(ext))
                        {
                            request.openDefault = true;
                            data["openable"] = true;
                        }
                    }
                }
            }
            catch (FolderIndex.Limit) { failure = "folder-limit"; }
            catch (InvalidDataException) { failure = readingCatalog ? (office ? "invalid-office" : "invalid-archive") :
                zip && !folder ? "invalid-zip" : "file-unavailable"; }
            catch (NotSupportedException) { failure = readingCatalog ? (office ? "office-limit" : "archive-limit") :
                zip && !folder ? "zip-limit" : "file-unavailable"; }
            catch (System.Xml.XmlException) { if (!readingCatalog || !office) throw; failure = "invalid-office"; }
            catch (DecoderFallbackException) { if (!archive) throw; failure = zip ? "invalid-zip" : "invalid-archive"; }
            catch (TimeoutException) { failure = "timeout"; }
            catch (Exception error)
            {
                if (!(error is IOException || error is UnauthorizedAccessException ||
                      error is System.ComponentModel.Win32Exception || error is InvalidOperationException)) throw;
                if (strictAccess && !readingCatalog && !sqlite) throw;
                failure = sqlite ? "sqlite-unavailable" :
                    readingCatalog ? (office ? "invalid-office" : "invalid-archive") : "file-unavailable";
            }

            if (!current()) return null;
            if (failure != null)
            {
                request.HasPreviewNotice = true;
                if (strictAccess && (failure == "file-unavailable" || failure == "cloud-only"))
                    throw new IOException(failure == "cloud-only" ? "File is not available offline." : "File is not accessible as a local file.");
                string failureKind = failure == "unsupported-type" || failure == "office-legacy" || failure == "archive-unavailable" ||
                    failure == "font-preview-disabled" || failure == "raw-preview-unavailable"
                    ? "unsupported" : failure == "too-large" || failure == "too-many-pixels" || failure == "cloud-only" ||
                    failure.EndsWith("-limit", StringComparison.Ordinal) ? "limit" : "failed";
                if (switchingSelection) return null;
                if (!folder && (long)request.metadata["size"] == 0)
                {
                    // For notices without a validated handle (including cloud
                    // placeholders), recover size from metadata without reading.
                    try { request.metadata["size"] = new FileInfo(source).Length; }
                    catch (IOException) { }
                    catch (UnauthorizedAccessException) { }
                }
                data = request.Notice(failureKind, failure);
                if (failure == "image-codec-unavailable")
                    data["noticeDetail"] = (bool)data["zh"] ? "请安装 Windows HEIF 图像扩展及相应的 HEVC/AV1 解码器。" :
                        "Install Windows HEIF Image Extensions and the matching HEVC or AV1 codec.";
                AddFormatNoticeDetail(data, failure, mode);
            }
            request.completeText = data.ContainsKey("body") && !Object.Equals(true, data.ContainsKey("truncated") ? data["truncated"] : null);
            if (failure == null && request.offerParts && (folder || request.pdf != null && request.pdf.Worker != null))
                request.OfferSessionParts(data, folder);
            if (archiveName == null)
            {
                request.AddReplacementCapabilities(data, folder);
                if (failure == null) request.OfferChildWindow(data, ext, worker);
            }
            staged = request.Publish(data, () => current() && (publish == null || publish()) && current());
            if (staged && failure == null && request.derivativeKey != null)
                cache.Remember(root, request.derivativeKey.Value, request.derivativeAsset ?? request.image,
                    request.derivativeData ?? data);
            if (staged && failure == null && archiveName == null && request.diskDerivative != null)
                cache.PersistAfterPublish(root, request.diskDerivative, request.derivativeAsset ?? request.image,
                    request.derivativeData ?? data);
            request.diskDerivative = null;
            request.derivativeData = null;
            request.derivativeKey = null;
            return staged ? request : null;
        }
        finally
        {
            if (!staged)
            {
                try { request.Cancel(); }
                finally { request.Dispose(); }
            }
            if (ownsCache && cache != null) cache.Dispose();
        }
    }

    private PreviewOffice.Window PrepareFirstSlide(PreviewOffice.Window first, FileStream source,
        PreviewEdit.Version version, string root, PreviewImages cache, Func<bool> current, Action start)
    {
        var projection = first ?? new PreviewOffice.Window(1, true) { FullDeck = true };
        var frameData = new Dictionary<string, object>();
        long change = PreviewImages.ChangeTime(source);
        var key = new PreviewImages.Key(version, "pptx:1", Original, change);
        if (change != 0) derivativeAsset = cache.Find(root, key, frameData);
        var diskKey = derivativeAsset == null ? PreviewImages.Identify(source, version, change, Original,
            "pptx", "slide1/gdi24/png/1024", 1) : null;
        if (diskKey != null && cache.TryDisk(root, directory, diskKey, frameData, current, out derivativeAsset))
        { derivativeKey = key; derivativeData = frameData; }
        if (derivativeAsset == null && start != null) start();
        projection.FirstFrame = (bytes, w, h) => {
            if (!current()) throw new TimeoutException();
            if (bytes != null)
            {
                derivativeAsset = cache.Stage(root, "png", bytes, null);
                frameData["width"] = frameData["imageWidth"] = w;
                frameData["height"] = frameData["imageHeight"] = h;
                if (change != 0) { derivativeKey = key; derivativeData = frameData; diskDerivative = diskKey; }
            }
            return derivativeAsset == null ? null : new { asset = derivativeAsset.Name,
                width = (int)frameData["width"], height = (int)frameData["height"] };
        };
        return projection;
    }

    private string PrepareImage(FileStream source, string decoderPath, string root, string worker, string mode,
        PreviewEdit.Version version, PreviewImages cache, Func<bool> current, Action start,
        Dictionary<string, object> data, WaitHandle[] cancellationSignals)
    {
        long size = version.Length;
        bool video = mode == "poster";
        if (!video && mode != "raw" && size > MediaWorker.SourceByteLimit) return "too-large";
        if (video && size < 12) return "media-failed";
        if (video) data["poster"] = true;
        long change = mode == "font" ? 0 : PreviewImages.ChangeTime(source);
        var key = new PreviewImages.Key(version, mode == "pdf" ? "pdf:1" : mode, Original, change);
        image = change == 0 ? null : cache.Find(root, key, data);
        var animation = (mode == "gif" || mode == "webp") && !data.ContainsKey("stillOnly") ? ProbeAnimation(source, mode) : null;
        if (animation != null) animation.Version = version;
        if (image != null)
        {
            data["image"] = image.Name;
            OfferAnimation(animation, data);
            return null;
        }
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
                data["width"] = (int)width;
                data["height"] = (int)height;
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
            string workerMode = animation != null && mode == "webp" ? "webp-first" : mode;
            var diskKey = mode == "pdf" ? PdfDiskKey(source, version, change, 1) :
                PreviewImages.Identify(source, version, change, Original, mode,
                    workerMode + "/wic/bounded-2048-3mp/worker-auto");
            if (cache.TryDisk(root, directory, diskKey, data, current, out image))
            {
                derivativeKey = key;
                data["image"] = image.Name;
                OfferAnimation(animation, data);
                return null;
            }
            string temp = Path.Combine(directory, "media.tmp");
            string failure = MediaWorker.Prepare(worker, workerMode, decoderPath, temp, () => {
                if (current()) return true;
                Cancel();
                return false;
            }, data, out kind, start, cancellationSignals);
            if (failure != null) return failure;
            if (!current()) return "file-unavailable";
            image = cache.Stage(root, kind, null, temp);
            diskDerivative = diskKey;
        }
        else
        {
            if (size > 65536)
            {
                image = cache.StageSource(root, directory, kind, source, (int)size, current);
                if (image == null) return "invalid-image";
            }
            else
            {
                var bytes = new byte[(int)size];
                if (Read(source, bytes) != bytes.Length || source.Length != size) return "invalid-image";
                image = cache.Stage(root, kind, bytes, null);
            }
            data["imageWidth"] = data["width"];
            data["imageHeight"] = data["height"];
        }
        if (change != 0) derivativeKey = key;
        data["image"] = image.Name;
        OfferAnimation(animation, data);
        return null;
    }

    private sealed class AnimationSource
    {
        internal string Mode;
        internal uint Width, Height;
        internal PreviewEdit.Version Version;
    }
    private AnimationSource pendingAnimation;

    private static AnimationSource ProbeAnimation(FileStream source, string mode)
    {
        long size = source.Length;
        if (size < 30 || size > PreviewImages.ByteLimit) return null;
        var header = new byte[30];
        if (Read(source, header) != header.Length) return null;
        source.Position = 0;
        uint width, height;
        if (mode == "gif")
        {
            string signature = Encoding.ASCII.GetString(header, 0, 6);
            if (signature != "GIF87a" && signature != "GIF89a") return null;
            width = BitConverter.ToUInt16(header, 6);
            height = BitConverter.ToUInt16(header, 8);
        }
        else
        {
            if (Encoding.ASCII.GetString(header, 0, 4) != "RIFF" || BitConverter.ToUInt32(header, 4) != size - 8 ||
                Encoding.ASCII.GetString(header, 8, 8) != "WEBPVP8X" || BitConverter.ToUInt32(header, 16) != 10 ||
                (header[20] & 2) == 0) return null;
            width = (uint)(1 + header[24] + (header[25] << 8) + (header[26] << 16));
            height = (uint)(1 + header[27] + (header[28] << 8) + (header[29] << 16));
        }
        if (width == 0 || height == 0 || width > 2048 || height > 2048 || width * height > 3000000) return null;
        return new AnimationSource { Mode = mode, Width = width, Height = height };
    }

    private void OfferAnimation(AnimationSource source, Dictionary<string, object> data)
    {
        // The fallback raster has already been validated, including EXIF. Do
        // not replace an oriented frame with an unverified player transform.
        if (source == null || data.ContainsKey("stillOnly")) return;
        pendingAnimation = source;
        data["visualSource"] = new { kind = source.Mode, asset = "visual." + source.Mode,
            width = source.Width, height = source.Height, deferred = true };
    }

    internal void CheckAnimation(Func<bool> current)
    {
        var animation = pendingAnimation;
        if (animation == null || !LiveSession() || !current()) return;
        pendingAnimation = null;
        string temporary = Path.Combine(directory, "visual-copy.tmp");
        try
        {
            using (PreviewOverview.PinParents(directory))
            using (PreviewOverview.Pin(directory))
            {
                bool ownsTemporary = false;
                try
                {
                    string path;
                    using (var snapshot = OpenSnapshot(animation.Version, out path))
                    {
                        var linked = snapshot as PreviewLinkedFile;
                        var stream = linked == null ? (FileStream)snapshot : linked.Stream;
                        stream.Position = 0;
                        using (var output = new FileStream(temporary, FileMode.CreateNew, FileAccess.Write, FileShare.None))
                        {
                            ownsTemporary = true;
                            var buffer = new byte[65536];
                            for (long left = animation.Version.Length; left > 0;)
                            {
                                if (!current() || (animation.Version.Length - left) % (1024 * 1024) == 0 && !LiveSession()) return;
                                int count = (int)Math.Min(buffer.Length, left);
                                if (Read(stream, buffer, count) != count) return;
                                output.Write(buffer, 0, count);
                                left -= count;
                            }
                        }
                        if (current() && LiveSession())
                        {
                            File.Move(temporary, Path.Combine(directory, "visual." + animation.Mode));
                            ownsTemporary = false;
                        }
                    }
                }
                finally { if (ownsTemporary) File.Delete(temporary); }
            }
        }
        catch (IOException) { } // Replaced or missing source: keep the verified still.
        catch (UnauthorizedAccessException) { }
    }

    internal string RequestPath { get { return Path.Combine(directory, "request.previewreq"); } }

    private static PreviewRequest NewRequest(string root, string source, Dictionary<string, object> metadata)
    {
        if (PreviewEdit.IsRedirected(Directory.CreateDirectory(root).FullName))
            throw new IOException("Redirected FlashPeek staging directory.");
        var directory = Path.Combine(root, Guid.NewGuid().ToString("D"));
        Directory.CreateDirectory(directory);
        return new PreviewRequest(directory, source, AcquireDirectoryLease(directory, fresh: true)) { metadata = metadata };
    }

    private static FileStream AcquireDirectoryLease(string directory, bool fresh = false)
    {
        if (PreviewEdit.IsRedirected(directory)) throw new IOException("Redirected FlashPeek request directory.");
        string leases = EnsureLeaseDirectory(Path.GetDirectoryName(directory));
        string path = Path.Combine(leases, Path.GetFileName(directory) + ".lease");
        // A fresh UUID must not reuse any file, including a reparse point.
        if (fresh) return new FileStream(path, FileMode.CreateNew, FileAccess.ReadWrite, FileShare.None,
            1, FileOptions.DeleteOnClose);
        try
        {
            if ((File.GetAttributes(path) & (FileAttributes.ReparsePoint | FileAttributes.Device | Cloud)) != 0)
                throw new IOException("Unsafe FlashPeek request lease.");
        }
        catch (FileNotFoundException) { } // New requests and abandoned directories have no lease yet.
        // Delete-on-close must not touch the request directory's timestamp.
        return new FileStream(path, FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None, 1, FileOptions.DeleteOnClose);
    }

    private static string EnsureLeaseDirectory(string root)
    {
        string leases = Directory.CreateDirectory(Path.Combine(root, LeaseDirectoryName)).FullName;
        if (PreviewEdit.IsRedirected(leases)) throw new IOException("Redirected FlashPeek lease directory.");
        return leases;
    }

    private Dictionary<string, object> Notice(string kind, string code)
    {
        edit = null;
        if (image != null) { image.Dispose(); image = null; }
        if (derivativeAsset != null) { derivativeAsset.Dispose(); derivativeAsset = null; }
        var data = new Dictionary<string, object>(metadata) { { "notice", new { kind, code } } };
        if (openDefault) data["openable"] = true;
        return data;
    }

    internal PreviewRequest ImageFailure(Func<bool> current)
    {
        var request = NewRequest(Path.GetDirectoryName(directory), Original, metadata);
        request.ExplorerSelection = ExplorerSelection;
        request.openDefault = openDefault;
        request.readOnlyRequested = readOnlyRequested;
        request.offerParts = offerParts;
        request.strictAccessRequested = strictAccessRequested;
        request.cliActionsRequested = cliActionsRequested;
        request.ForceNewWindow = ForceNewWindow || IsolatedPid() != 0;
        bool staged = false;
        try
        {
            var mode = MediaWorker.Mode(Path.GetExtension(Original).TrimStart('.').ToLowerInvariant());
            string code = MediaWorker.Failure(mode);
            var data = request.Notice(mode == "raw" ? "unsupported" : "failed", code);
            AddFormatNoticeDetail(data, code, mode);
            request.AddReplacementCapabilities(data, false);
            staged = request.Publish(data, current);
            return staged ? request : null;
        }
        finally { if (!staged) request.Dispose(); }
    }

    private static void AddFormatNoticeDetail(Dictionary<string, object> data, string failure, string mode)
    {
        bool zh = (bool)data["zh"];
        if (failure == "font-preview-disabled")
            data["noticeDetail"] = zh ? "字体预览默认关闭，可在托盘菜单中开启。" :
                "Font previews are off by default. Enable them in the tray menu.";
        else if (failure == "font-preview-unavailable")
            data["noticeDetail"] = zh ? "Windows 无法加载此 TrueType/OpenType 字体用于预览。" :
                "Windows could not load this TrueType/OpenType font for preview.";
        else if (failure == "raw-preview-unavailable" || mode == "raw" && failure == "timeout")
            data["noticeDetail"] = zh ? "没有在安全读取范围内找到可用的 RAW 内嵌 JPEG。不会解码传感器图像。" :
                "No usable embedded JPEG was found within the RAW preview limits. Sensor data is not decoded.";
    }

    private bool Publish(Dictionary<string, object> data, Func<bool> current)
    {
        if (!current()) return false;
        string temp = Path.Combine(directory, "request.tmp");
        using (var writer = new StreamWriter(temp, false, Utf8)) WritePayload(writer, data);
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

    // Keep the Framework serializer's escaping and size checks, but don't
    // flatten a multi-chunk text payload to a second large UTF-16 string.
    private static void WritePayload(StreamWriter writer, object payload)
    {
        var serializer = new JavaScriptSerializer();
        var fields = payload as Dictionary<string, object>;
        object body;
        if (fields == null || !fields.TryGetValue("body", out body) || !(body is string) || ((string)body).Length < 16384)
        {
            writer.Write(serializer.Serialize(payload));
            return;
        }
        var json = new StringBuilder();
        serializer.Serialize(payload, json);
        var buffer = new char[8192];
        for (int at = 0; at < json.Length;)
        {
            int count = Math.Min(buffer.Length, json.Length - at);
            json.CopyTo(at, buffer, 0, count);
            writer.Write(buffer, 0, count);
            at += count;
        }
    }

    // ASCII paging needs no intermediate char array. As in BoundedHead,
    // validate even the hidden suffix and preserve CR/LF byte offsets.
    private static string PlainPagedHead(byte[] bytes, int count, out int end)
    {
        end = count;
        int lines = 1, column = 0;
        for (int i = 0; i < count; i++)
        {
            byte c = bytes[i];
            if (c == '\r' || c == '\n')
            {
                if (lines == PreviewEdit.LineLimit && i < end) end = i;
                if (c == '\r' && i + 1 < count && bytes[i + 1] == '\n') ++i;
                ++lines;
                column = 0;
            }
            else
            {
                if ((c < 32 && c != '\t') || c >= 127) { end = count; return null; }
                if (++column > PreviewEdit.ColumnLimit && i < end) end = i;
            }
        }
        return Encoding.ASCII.GetString(bytes, 0, end);
    }

    private static bool AsciiTextByte(byte value)
    {
        return value >= 32 && value <= 126 || value == '\t' || value == '\r' || value == '\n';
    }

    private static bool DetectUtf16Lane(byte[] bytes, int count, out bool bigEndian)
    {
        int little = 0, big = 0, pairs = Math.Min(count / 2, 512);
        for (int i = 0; i < pairs * 2; i += 2)
        {
            if (AsciiTextByte(bytes[i]) && bytes[i + 1] == 0) little++;
            if (AsciiTextByte(bytes[i + 1]) && bytes[i] == 0) big++;
        }
        bigEndian = big != 0;
        return (little == 0 || big == 0) && Math.Max(little, big) >= Math.Max(2, pairs / 3);
    }

    private static bool IsAscii(char[] chars, int length)
    {
        for (int i = 0; i < length; i++)
            if (chars[i] >= 128) return false;
        return true;
    }

    // Resolve one code point at the page seam without projecting it into the
    // head. A streaming UTF-8 decoder otherwise accepts an incomplete GB lead
    // as a possible UTF-8 prefix, and legacy detection may see no CJK at all.
    private static int ProbeTextSeam(Decoder decoder, byte[] bytes, int count, int sample, bool partial,
        char[] chars, int length)
    {
        for (int i = count; i < sample; i++)
        {
            int written = decoder.GetChars(bytes, i, 1, chars, length, !partial && i + 1 == sample);
            if (written != 0) return written;
        }
        return 0;
    }

    private bool ReadText(FileStream stream, long size, string path, string ext, string editMode,
        bool readOnly, bool writable, bool redirected,
        PreviewEdit.Version version, Dictionary<string, object> data, out PreviewEdit edit, out TextSession paging)
    {
        edit = null;
        paging = null;
        bool fullSvg = ext == "svg" && size <= 2 * 1024 * 1024;
        int limit = fullSvg ? (int)size : PreviewEdit.TextLimit;
        const int seamLookahead = 4; // At most one UTF-8 or GB18030 code point beyond the head.
        var bytes = new byte[(int)Math.Min(size, (long)limit + (fullSvg ? 0 : seamLookahead))];
        int sample = Read(stream, bytes), count = Math.Min(sample, limit);
        long actual = writable ? size : stream.Length;
        bool partial = size != sample || actual != sample;
        bool truncated = size != count || actual != count;
        int bom = count >= 3 && bytes[0] == 0xEF && bytes[1] == 0xBB && bytes[2] == 0xBF ? 3 : 0;
        Encoding encoding = Utf8;
        string encodingName = "utf-8";
        if (count >= 2 && ((bytes[0] == 0xFF && bytes[1] == 0xFE) || (bytes[0] == 0xFE && bytes[1] == 0xFF)))
        {
            if (count >= 4 && bytes[0] == 0xFF && bytes[1] == 0xFE && bytes[2] == 0 && bytes[3] == 0) return false;
            bool bigEndian = bytes[0] == 0xFE;
            encoding = new UnicodeEncoding(bigEndian, true, true);
            encodingName = bigEndian ? "utf-16be" : "utf-16le";
            bom = 2;
        }
        else if (bom == 0 && count >= 4 && (truncated || count % 2 == 0))
        {
            // Only infer BOM-less UTF-16 from a consistent ASCII/NUL byte lane.
            bool bigEndian;
            if (DetectUtf16Lane(bytes, count, out bigEndian))
            {
                encodingName = bigEndian ? "utf-16be" : "utf-16le";
                encoding = new UnicodeEncoding(bigEndian, false, true);
            }
        }
        bool probe = sample > count && bom == 0 && encoding == Utf8 &&
            (bytes[count] >= 128 || bytes[count - 1] >= 128);
        bool paged = size > PreviewEdit.TextLimit && !fullSvg;
        var page = paged ? new TextSession { Encoding = encodingName, Bom = bom, Size = size, Version = version } : null;
        int headEnd = count;
        string body = paged && bom == 0 && encoding == Utf8 && !probe
            ? PlainPagedHead(bytes, count, out headEnd) : null;
        bool lf = false, crlf = false, cr = false;
        if (body == null)
        {
            var chars = new char[encoding == Utf8 ? sample - bom : (sample - bom) / 2];
            int length;
            try
            {
                var decoder = encoding.GetDecoder();
                length = decoder.GetChars(bytes, bom, count - bom, chars, 0, !truncated);
                // A UTF-8 decoder can buffer up to three bytes; any larger difference
                // already implies a complete non-ASCII code point in the head.
                if (probe && length >= count - (seamLookahead - 1) && IsAscii(chars, length))
                    ProbeTextSeam(decoder, bytes, count, sample, partial, chars, length);
            }
            catch (DecoderFallbackException)
            {
                if (bom != 0 || encoding != Utf8) return false;
                if (!DecodeChinese(bytes, count, sample, chars, truncated, partial, out length, out encodingName)) return false;
            }

            if (paged)
            {
                page.Encoding = encodingName; // DecodeChinese may have selected a legacy codec.
                body = page.BoundedHead(chars, length, bytes, count, out headEnd);
                if (body == null) return false;
            }
            else
            {
                int write = 0, lines = 1, column = 0;
                for (int i = 0; i < length; i++)
                {
                    char c = chars[i];
                    if (c == '\r' || c == '\n')
                    {
                        if (c == '\n') lf = true;
                        else if (i + 1 < length && chars[i + 1] == '\n') { crlf = true; i++; }
                        else cr = true;
                        if (fullSvg || lines < PreviewEdit.LineLimit) chars[write++] = '\n';
                        else truncated = true;
                        lines++;
                        column = 0;
                    }
                    else
                    {
                        if (Char.IsControl(c) && c != '\t' || c == '\uFFFE' || c == '\uFFFF') return false;
                        if (fullSvg || lines <= PreviewEdit.LineLimit && column < PreviewEdit.ColumnLimit)
                            chars[write++] = c;
                        else if (lines <= PreviewEdit.LineLimit && column == PreviewEdit.ColumnLimit)
                        {
                            if (Char.IsHighSurrogate(chars[write - 1])) write--;
                            truncated = true;
                        }
                        column++;
                    }
                }
                if (fullSvg && !truncated && size > PreviewEdit.TextLimit)
                {
                    using (var writer = new StreamWriter(Path.Combine(directory, "source.txt"), false, Utf8))
                        writer.Write(chars, 0, write);
                    data["visualSource"] = new { kind = "svg", staged = true };
                    body = "";
                }
                else body = new string(chars, 0, write);
            }
        }
        if (paged)
        {
            // OpenText can stage a read-only head alongside a writer. Do not offer
            // a cursor for a short read or a detectably different snapshot.
            PreviewEdit.Version after;
            if (headEnd <= bom || sample != bytes.Length || !redirected &&
                (!PreviewEdit.IsLocalHandle(stream, path, out after) || !after.Equals(version))) throw new IOException();
            paging = page;
            paging.End = paging.HeadEnd = headEnd;
            data["textPaging"] = paging.Page("head", 0, headEnd);
        }
        data["ext"] = ext;
        data["truncated"] = truncated;
        data["body"] = body;
        data["encoding"] = encodingName;
        if (fullSvg && !truncated && size <= PreviewEdit.TextLimit)
            data["visualSource"] = new { kind = "svg" }; // Inert text; the consumer must sanitize before rendering.
        // The caller has already pinned and validated the path used to open it.
        string reason = redirected ? "directory-link" :
            encodingName != "utf-8" ? "non-utf8" : truncated ? "truncated" :
            (lf && crlf || cr && (lf || crlf)) ? "mixed-line-endings" : cr ? "cr-line-endings" :
            version.Links != 1 ? "hard-link" : readOnly ? "requested-read-only" :
            editMode == null ? "unsupported-extension" : (version.Attributes & FileAttributes.ReadOnly) != 0 ? "file-read-only" :
            !writable ? "write-unavailable" : null;
        if (reason == null) edit = PreviewEdit.TryCreate(path, version, bytes, bom != 0, crlf);
        if (edit != null)
        {
            if (editMode == "manual") data["saveMode"] = "manual";
            else data["editable"] = true;
        }
        // v1 viewers only recognize the old top-level directory-link enum.
        else data["readOnly"] = new { readOnlyReason = reason ?? "snapshot-changed" };
        return true;
    }

    private static bool HasChineseText(char[] chars, int start, int end)
    {
        // Require a printable CJK signal rather than accepting arbitrary high bytes.
        for (int i = start; i < end; i++)
            if (chars[i] >= '\u3400' && chars[i] <= '\u9FFF' || chars[i] >= '\u3000' && chars[i] <= '\u303F' ||
                chars[i] >= '\uFF01' && chars[i] <= '\uFF60' ||
                chars[i] >= '\uD840' && chars[i] <= '\uD87E' && i + 1 < end && Char.IsLowSurrogate(chars[i + 1])) return true;
        return false;
    }

    private static bool DecodeChinese(byte[] bytes, int count, int sample, char[] chars, bool truncated, bool partial,
        out int length, out string name)
    {
        foreach (int codePage in new[] { 54936, 936 })
        {
            var encoding = Encoding.GetEncoding(codePage, EncoderFallback.ExceptionFallback, DecoderFallback.ExceptionFallback);
            try
            {
                var decoder = encoding.GetDecoder();
                length = decoder.GetChars(bytes, 0, count, chars, 0, !truncated);
                if (HasChineseText(chars, 0, length) ||
                    HasChineseText(chars, length, length + ProbeTextSeam(decoder, bytes, count, sample, partial, chars, length)))
                {
                    name = codePage == 54936 ? "gb18030" : "gbk";
                    return true;
                }
            }
            catch (DecoderFallbackException) { }
        }
        name = null;
        length = 0;
        return false;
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

    // APP1 other than EXIF (for example XMP) does not affect orientation.
    // Malformed EXIF or non-identity orientation requires the worker.
    private static bool NeedsExifTransform(Stream stream, byte[] bytes, int payload)
    {
        if (payload < 6 || Read(stream, bytes, 6) != 6) return true;
        if (bytes[0] != 'E' || bytes[1] != 'x' || bytes[2] != 'i' || bytes[3] != 'f') return false;
        if (bytes[4] != 0 || bytes[5] != 0 || payload < 14) return true;
        long tiff = stream.Position;
        int length = payload - 6;
        if (Read(stream, bytes, 8) != 8) return true;
        bool little = bytes[0] == 'I' && bytes[1] == 'I';
        if (!little && !(bytes[0] == 'M' && bytes[1] == 'M')) return true;
        if (ExifNumber(bytes, 2, 2, little) != 42) return true;
        uint offset = ExifNumber(bytes, 4, 4, little);
        if (length < 14 || offset < 8 || offset > length - 6) return true;
        stream.Position = tiff + offset;
        if (Read(stream, bytes, 2) != 2) return true;
        uint entries = ExifNumber(bytes, 0, 2, little);
        if (entries > (length - offset - 6) / 12) return true;
        bool found = false;
        for (uint i = 0; i < entries; i++)
        {
            if (Read(stream, bytes, 12) != 12) return true;
            if (ExifNumber(bytes, 0, 2, little) != 274) continue;
            if (found || ExifNumber(bytes, 2, 2, little) != 3 || ExifNumber(bytes, 4, 4, little) != 1 ||
                ExifNumber(bytes, 8, 2, little) != 1) return true;
            found = true;
        }
        return false;
    }

    private static uint ExifNumber(byte[] bytes, int offset, int count, bool little)
    {
        uint value = 0;
        for (int i = 0; i < count; i++)
            value = (value << 8) | bytes[offset + (little ? count - 1 - i : i)];
        return value;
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
        long end = Math.Min(length, JpegProbeLimit);
        while (stream.Position <= end - 4 && current())
        {
            if (stream.ReadByte() != 0xFF) return false;
            int marker;
            do { marker = stream.ReadByte(); } while (marker == 0xFF && stream.Position < end);
            long start = stream.Position;
            if (start >= end) break;
            if (marker < 0 || marker == 0xD9) return false;
            if (marker == 0xDA) return width != 0 && height != 0;
            if (Read(stream, bytes, 2) != 2) return false;
            int segment = (bytes[0] << 8) | bytes[1];
            if (segment < 2 || segment > length - start) return false;
            if (segment > end - start) break;
            if (marker == 0xE1 && !exif) exif = NeedsExifTransform(stream, bytes, segment - 2);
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

    internal void HandleFileAction()
    {
        try
        {
            if (!Has("locate") && openDefault && IsLocalPath(Original))
                using (PreviewOverview.PinParents(Original))
                {
                    if ((File.GetAttributes(Original) & (Cloud | NonFile | FileAttributes.ReparsePoint)) == 0)
                        using (var input = new FileStream(Original, FileMode.Open, FileAccess.Read, FileShare.Read))
                        {
                            PreviewEdit.Version version;
                            if (PreviewEdit.IsLocalHandle(input, Original, out version) && ShellSelection.OpenDefault(Original)) return;
                        }
                }
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        ShellSelection.Locate(Original);
    }

    internal void Watch(Action changed)
    {
        sessionWake = changed;
        if (watcher != null) watcher.Dispose();
        watcher = new FileSystemWatcher(directory) { NotifyFilter = NotifyFilters.FileName };
        watcher.Created += (sender, entry) => changed();
        watcher.Renamed += (sender, entry) => changed();
        watcher.Error += (sender, entry) => changed();
        watcher.EnableRaisingEvents = true;
        StartSourceWatch(changed);
    }

    internal void CheckSave()
    {
        if (edit == null) return;
        string payload = Path.Combine(directory, "save.json");
        if (!File.Exists(payload)) return;
        using (PreviewOverview.PinParents(directory))
        using (PreviewOverview.Pin(directory))
        {
            string claimed = ClaimSaveCommand(payload);
            if (claimed != null) CheckSave(claimed);
        }
    }

    internal static string ClaimSaveCommand(string payload)
    {
        // Only the request's broker consumes saves. A retry owns the public
        // mailbox again as soon as the move succeeds; never delete that name
        // after reading the older command.
        string claimed = Path.ChangeExtension(payload, ".work");
        File.Delete(claimed); // Retry a failed cleanup from the prior consume.
        try { File.Move(payload, claimed); }
        catch (FileNotFoundException) { return null; }
        return claimed;
    }

    private void CheckSave(string claimed)
    {
        var serializer = new JavaScriptSerializer { MaxJsonLength = SavePayloadLimit, RecursionLimit = 4 };
        Dictionary<string, object> data;
        try
        {
            if ((File.GetAttributes(claimed) & FileAttributes.ReparsePoint) != 0) return;
            using (var stream = new FileStream(claimed, FileMode.Open, FileAccess.Read, FileShare.Read))
            {
                if (stream.Length > SavePayloadLimit) return;
                var bytes = new byte[(int)stream.Length];
                if (Read(stream, bytes) != bytes.Length || stream.Length != bytes.Length) return;
                data = serializer.Deserialize<Dictionary<string, object>>(Utf8.GetString(bytes));
            }
        }
        catch (ArgumentException) { return; }
        catch (InvalidOperationException) { return; }
        finally { File.Delete(claimed); }

        object number, value;
        if (data == null || data.Count != 2 || !data.TryGetValue("revision", out number) ||
            (!(number is int) && !(number is long)) || !data.TryGetValue("body", out value) || !(value is string)) return;
        long revision = Convert.ToInt64(number);
        if (revision <= lastRevision || revision > 9007199254740991L) return;
        lastRevision = revision;
        // The common viewer validates structured syntax before emitting save.json.
        // This host (and protocol peers) still independently enforce write authority,
        // snapshot identity, encoding, line endings and byte limits.
        var before = edit.SnapshotVersion;
        var status = Has("closed") || Has("open") || Has("locate") || Has("failed") || Has("cancelled") ?
            "conflict" : edit.Save((string)value);
        // Only adopt a version the writer verified against the exact bytes saved.
        if (!before.Equals(edit.SnapshotVersion)) sourceVersion = edit.SnapshotVersion;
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
        return !IsPinned() && !Has("closed") && !Has("open") && !Has("locate") && !Has("failed") && !Has("cancelled") && info.Exists && info.Length == 10 &&
            File.ReadAllText(ready) == "dismiss-v1";
    }

    internal void Launch(string viewer, bool dismiss = false, bool space = false)
    {
        using (StartViewer(viewer, dismiss, space)) { }
    }

    internal Process StartViewer(string viewer, bool dismiss = false, bool space = false)
    {
        string folder = Path.GetDirectoryName(viewer);
        bool independent = !dismiss && (ForceNewWindow || HasComparisonWindow(Path.Combine(folder, "FlashPeek.Runner.exe")));
        string command = "\"" + (dismiss ? "--dismiss-preview=" : "") + RequestPath + "\"" +
            (dismiss && space ? " --space" : "") + (independent ? " --new-window" : "");
        var start = new ProcessStartInfo(viewer, command)
        {
            UseShellExecute = false, CreateNoWindow = true,
            WorkingDirectory = folder
        };
        if (NestedWindow) start.EnvironmentVariables["FLASHPEEK_NESTED"] = "1";
        return Process.Start(start);
    }

    internal static string EnsureRoot(bool cli = false, string roaming = null)
    {
        // Exclude all older namespaces, including v2 requests with inline leases.
        string path = roaming ?? Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
        if (String.IsNullOrEmpty(path)) throw new IOException("Could not locate roaming AppData.");
        foreach (string name in new[] { "dev.flashpeek.windows", "requests", cli ? "cli" : "windows", "v2", "sessions" })
        {
            path = Path.Combine(path, name);
            if ((Directory.CreateDirectory(path).Attributes & FileAttributes.ReparsePoint) != 0)
                throw new IOException("Redirected FlashPeek staging directory.");
        }
        EnsureLeaseDirectory(path);
        return path;
    }

    internal uint RecyclePid()
    {
        return ReadRunnerMarker(directory, "recycle");
    }

    internal static void SchedulePrune(bool cli = false)
    {
        ThreadPool.QueueUserWorkItem(ignored => {
            try { Prune(cli); }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        });
    }

    internal static void Prune(bool cli = false, string roaming = null)
    {
        var root = EnsureRoot(cli, roaming);
        var cutoff = DateTime.UtcNow.AddDays(-1);
        foreach (var entry in new DirectoryInfo(root).EnumerateFileSystemInfos())
        {
            if ((entry.Attributes & FileAttributes.ReparsePoint) != 0 || entry.LastWriteTimeUtc >= cutoff) continue;
            Guid id;
            if (entry is DirectoryInfo && Guid.TryParseExact(entry.Name, "D", out id))
            {
                try { new PreviewRequest(entry.FullName, null, AcquireDirectoryLease(entry.FullName)).Dispose(); }
                catch (IOException) { } // A live broker (or another pruner) still owns the directory.
                catch (UnauthorizedAccessException) { } // Without a lease, leave the directory untouched.
            }
            else if (entry is FileInfo && PreviewImages.NamePattern.IsMatch(entry.Name))
            {
                try { entry.Delete(); }
                catch (IOException) { } // A live raster pin denies deletion. Continue sweeping other entries.
                catch (UnauthorizedAccessException) { }
            }
        }
    }

    public void Dispose()
    {
        DrainReplacementPreparation();
        CloseSessionParts();
        DropReplacement();
        var session = pdf;
        StopSourceWatch();
        if (watcher != null) { watcher.Dispose(); watcher = null; }
        if (archiveSession != null && archiveSession.Preview != null) archiveSession.Preview.Dispose();
        foreach (var asset in officeImages) asset.Dispose();
        officeImages.Clear();
        if (image != null) { image.Dispose(); image = null; }
        if (derivativeAsset != null) { derivativeAsset.Dispose(); derivativeAsset = null; }
        if (session != null) { session.Dispose(); pdf = null; }
        if (playbackLease != null) { playbackLease.Dispose(); playbackLease = null; }
        // Keep the lease until the PDF worker has released all temporary files.
        if (session != null) session.DrainText();
        CleanupDirectory(session != null);
    }

    private void CleanupDirectory(bool hadPdf)
    {
        try
        {
            // A second close can retry after a viewer releases a staging marker.
            using (directoryLease ?? AcquireDirectoryLease(directory))
            {
                directoryLease = null;
                RetryTransientCleanup(() => {
                    if (!PreviewEdit.IsRedirected(directory)) DeleteStagingFiles(hadPdf);
                });
            }
        }
        catch (IOException) { } // Retry abandoned copies on a later session.
        catch (UnauthorizedAccessException) { }
    }

    // The viewer can still be releasing a read handle or finishing an atomic
    // marker write. Retry the allowlisted pass while the broker still holds its
    // lease, never recursively deleting unknown files.
    internal static void RetryTransientCleanup(Action cleanup)
    {
        for (int attempt = 0; ; ++attempt)
        {
            try { cleanup(); return; }
            catch (IOException error)
            {
                int code = error.HResult & 0xffff;
                if (attempt == 5 || (code != 32 && code != 33 && code != 145)) throw;
                Thread.Sleep(25);
            }
        }
    }

    private void DeleteStagingFiles(bool hadPdf)
    {
        if (partLanes != null || Original == null) CleanPartMarkers();
        foreach (var marker in Markers) File.Delete(Path.Combine(directory, marker));
        if (hadPdf || Original == null) foreach (var marker in PdfMarkers) File.Delete(Path.Combine(directory, marker));
        if (archiveSession != null || Original == null)
            foreach (var marker in ArchiveMarkers) File.Delete(Path.Combine(directory, marker));
        if (archiveSession != null && archiveSession.Asset != null) File.Delete(archiveSession.Asset);
        if (archiveSession != null && archiveSession.Prefix != null) File.Delete(archiveSession.Prefix);
        if (archiveSession != null && archiveSession.RetiredPrefix != null) File.Delete(archiveSession.RetiredPrefix);
        for (int page = 2; page <= folderPageCount + 1; ++page)
            File.Delete(Path.Combine(directory, FolderPagePrefix + page + ".json"));
        if (videoFrame != null || Original == null || partLanes != null && partLanes[0].Operation == "media-playback")
            foreach (var item in Directory.EnumerateFiles(directory, "video-frame-*.jpg"))
                if (System.Text.RegularExpressions.Regex.IsMatch(Path.GetFileName(item),
                    @"\Avideo-frame-[0-9a-f]{32}\.jpg\z")) File.Delete(item);
        if (Original == null)
            foreach (var item in Directory.EnumerateFiles(directory))
                if (System.Text.RegularExpressions.Regex.IsMatch(Path.GetFileName(item),
                    @"^(folder-page-[0-9]+\.json|archive-item-[0-9a-f]{32}(\.[a-z0-9]+)?(\.head)?)$")) File.Delete(item);
        if (playbackAsset != null) File.Delete(playbackAsset);
        else if (Original == null) foreach (string ext in PlaybackExtensions) File.Delete(Path.Combine(directory, "media." + ext));
        if (Original == null) File.Delete(Path.Combine(directory, "media-playback.copy"));
        File.Delete(Path.Combine(directory, "cancelled"));
        Directory.Delete(directory);
    }
}
