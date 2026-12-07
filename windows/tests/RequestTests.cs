using System;
using System.Collections.Generic;
using System.Diagnostics;
using System.Drawing;
using System.Drawing.Imaging;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;

internal static partial class RequestTests
{
    private static void CheckPartProtocol(string workspace)
    {
        var fixture = Directory.CreateDirectory(Path.Combine(workspace, Guid.NewGuid().ToString())).FullName;
        try
        {
            var source = Directory.CreateDirectory(Path.Combine(fixture, "list")).FullName;
            File.WriteAllText(Path.Combine(source, "one.txt"), "1");
            string root = Path.Combine(fixture, "stage"), dir;
            using (var request = PreviewRequest.Stage(source, root))
            {
                Require(!ReadSessionFile(request, "request.previewreq").ContainsKey("sessionParts"), "v1 snapshot needs no negotiation");
            }
            using (var request = PreviewRequest.Stage(source, root, sessionParts: true))
            {
                dir = Path.GetDirectoryName(request.RequestPath);
                var id = Path.GetFileName(dir);
                var offer = (Dictionary<string, object>)ReadSessionFile(request, "request.previewreq")["sessionParts"];
                Require(Object.Equals(offer["session"], id) && Object.Equals(offer["kind"], "folder"), "session constrained to its staging UUID");
                WriteSessionFile(request, "ready", "");
                const string lane = "part-folder-index";
                var json = new JavaScriptSerializer();
                Action<string, int, string, int> send = (session, generation, operation, revision) => {
                    WriteSessionFile(request, lane + ".json", json.Serialize(new { session, generation, operation, revision, index = 0 }));
                    request.CheckContentActions(() => true);
                };
                send(Guid.NewGuid().ToString(), 1, "folder-index", 42);
                send(id, 2, "folder-index", 42);
                send(id, 1, "pdf-page", 42);
                Require(!request.Has(lane + "-result.json"), "foreign session, generation and operation rejected");
                send(id, 1, "folder-index", 1);
                Require(SpinWait.SpinUntil(() => request.Has(lane + "-result.json"), 4000), "valid low revision not poisoned");
                var reply = ReadSessionFile(request, lane + "-result.json");
                Require(Object.Equals(reply["status"], "ok") && Object.Equals(reply["revision"], 1) &&
                    Object.Equals(((Dictionary<string, object>)reply["value"])["total"], 1), "requested exact folder snapshot");
                string receipt = Path.Combine(dir, lane + "-result.json");
                using (File.OpenRead(receipt)) // Hold old revision without FILE_SHARE_DELETE during publish.
                {
                    send(id, 1, "folder-index", 2);
                    Require(SpinWait.SpinUntil(() => File.Exists(Path.ChangeExtension(receipt, ".tmp")), 2000),
                        "new receipt prepared while previous revision still open");
                }
                Require(SpinWait.SpinUntil(() => !File.Exists(Path.ChangeExtension(receipt, ".tmp")), 2000) &&
                    Object.Equals(ReadSessionFile(request, lane + "-result.json")["revision"], 2),
                    "short reader lock does not lose newer receipt");
                File.Delete(Path.Combine(dir, lane + "-result.json"));
                send(id, 1, "folder-index", 1);
                WriteSessionFile(request, "closed", "");
                send(id, 1, "folder-index", 3);
                Require(!request.Has(lane + "-result.json"), "replayed and closed commands cannot publish");
            }
            Require(!Directory.Exists(dir), "request and part staging released together");
            Console.WriteLine("Read-only session protocol regressions passed.");
        }
        finally { Directory.Delete(fixture, true); }
    }

    public static void Main(string[] args)
    {
        try { Run(args); }
        catch (Exception error)
        {
            Console.Error.WriteLine(error);
            Environment.ExitCode = 1;
        }
    }

    private static void Run(string[] args)
    {
        if (args.Length == 2 && args[0] == "--graphviz") { CheckGraphviz(args[1]); return; }
        if (args.Length == 2 && args[0] == "--session-protocol") { CheckPartProtocol(args[1]); return; }
        if (args.Length == 4 && args[0] == "--inspect") {
            using (var request = PreviewRequest.Stage(args[1], args[2], args[3]))
            {
                var data = ReadRequestDirectory(Path.GetDirectoryName(request.RequestPath));
                object visual;
                if (data.TryGetValue("visualSource", out visual))
                {
                    var source = (Dictionary<string, object>)visual;
                    object asset;
                    if (source.TryGetValue("asset", out asset))
                    {
                        WriteSessionFile(request, "ready", "");
                        request.CheckAnimation(() => true);
                        Require(File.ReadAllBytes(Path.Combine(Path.GetDirectoryName(request.RequestPath), (string)asset))
                            .SequenceEqual(File.ReadAllBytes(args[1])), "animation source is staged byte-for-byte");
                    }
                }
                Console.WriteLine(File.ReadAllText(request.RequestPath));
            }
            return;
        }
        if (args.Length == 4 && args[0] == "--measure") {
            var clock = Stopwatch.StartNew();
            using (var request = PreviewRequest.Stage(args[1], args[2], args[3]))
            {
                double milliseconds = clock.Elapsed.TotalMilliseconds;
                Require(request != null, "fixture request published");
                var data = ReadSessionFile(request, "request.previewreq");
                Console.WriteLine(new JavaScriptSerializer().Serialize(new {
                    milliseconds, size = data["size"], media = data.ContainsKey("media"),
                    body = data.ContainsKey("body"), paging = data.ContainsKey("textPaging") }));
            }
            return;
        }
        if (args.Length == 3 && args[0] == "--product-regressions") { CheckProductRegressions(args[1], args[2]); return; }
        if (args.Length == 3 && args[0] == "--media-loading") {
            string fixture = Directory.CreateDirectory(Path.Combine(args[1], Guid.NewGuid().ToString("N"))).FullName;
            try { CheckMediaLoading(fixture, Path.Combine(fixture, "requests"), args[2]); }
            finally { Directory.Delete(fixture, true); }
            return;
        }
        if (args.Length == 3 && args[0] == "--media-pipes") { CheckDetachedMediaPipes(args[1], args[2]); return; }
        if (args.Length == 1 && args[0] == "--wait") { Console.ReadLine(); return; }
        if (args.Length == 2 && args[0] == "--prune-cli") { PreviewRequest.Prune(cli: true, roaming: args[1]); return; }
        if (args.Length == 4 && args[0] == "--hold-pdf") { HoldPdf(args[1], args[2], args[3]); return; }
        if (args.Length == 3) { RunWorkerFixture(args); return; }
        string fixtures = Path.Combine(Path.GetFullPath(args[0]), Guid.NewGuid().ToString("N"));
        string worker = Path.GetFullPath(args[1]);
        CheckColdShellSelection();
        CheckPartProtocol(args[0]);
        CheckProductRegressions(args[0], worker);
        string root = Path.Combine(fixtures, "windows");
        Directory.CreateDirectory(fixtures);
        var md = Path.Combine(fixtures, "Markdown.md");
        var png = Path.Combine(fixtures, "image.png");
        var jpg = Path.Combine(fixtures, "image.jpg");
        var unknown = Path.Combine(fixtures, "document.bin");
        var config = Path.Combine(fixtures, "config.toml");
        var script = Path.Combine(fixtures, "script.ps1");
        var env = Path.Combine(fixtures, ".env.toml");
        var alias = Path.Combine(fixtures, "linked.toml");
        var large = Path.Combine(fixtures, "large.png");
        var same = Path.Combine(fixtures, "same.png");
        var sameJpg = Path.Combine(fixtures, "same.jpg");
        var broken = Path.Combine(fixtures, "broken.mp4");
        try
        {
            File.WriteAllText(md, "# 中文 😀\r\n\r\nHello", Encoding.UTF8);
            CheckTransientRequestCleanup(md, root);
            CheckCli(fixtures, md, worker);
            CatalogTests.Run(fixtures, root);
            CheckSqlite(fixtures, root);
            CheckNotebook(fixtures, root);
            using (var request = PreviewRequest.Stage(md, root))
            {
                var data = ReadRequest(root);
                Require((string)data["body"] == "# 中文 😀\n\nHello", "UTF-8, BOM, and line endings");
                Require(!(bool)data["openable"] && (bool)data["locatable"] && (bool)data["editable"] &&
                    !data.ContainsKey("saveMode") && !data.ContainsKey("path"), "autosave without exposing original path");
                Require(Save(request, 1, "# 已编辑 😀\n\nHello") == "saved", "first autosave");
                Require(File.ReadAllBytes(md).SequenceEqual(Encoding.UTF8.GetPreamble().Concat(
                    Encoding.UTF8.GetBytes("# 已编辑 😀\r\n\r\nHello"))), "preserves the BOM and CRLF on disk");
                Require(Save(request, 2, "# 又改了\n\nHello") == "saved", "updates the baseline after each save");
                File.WriteAllText(md, "External change", Encoding.UTF8);
                Require(Save(request, 3, "Uncommitted draft") == "conflict" &&
                    File.ReadAllText(md) == "External change", "does not overwrite changes on disk");
            }
            Require(EmptyStaging(root), "cleans up a finished text request");

            CheckRecycle(root, md);

            File.WriteAllText(config, "mode = 'original'\n");
            using (var request = PreviewRequest.Stage(config, root))
            {
                Require((bool)ReadRequest(root)["editable"], "a complete TOML config can autosave");
                Require(Save(request, 1, "mode = 'changed'\n") == "saved" &&
                    File.ReadAllText(config) == "mode = 'changed'\n", "a TOML config writes back to its original");
                Require(Save(request, 2, new string('a', 8193)) == "limit", "write side independently bounds lines");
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
            using (PreviewRequest.Stage(md, root)) RequireNotice(ReadRequest(root), "failed", "invalid-text");
            File.WriteAllBytes(md, new byte[] { 0x41, 0x00, 0x42 });
            using (PreviewRequest.Stage(md, root)) RequireNotice(ReadRequest(root), "failed", "invalid-text");
            File.WriteAllText(unknown, "not a previewable format");
            using (PreviewRequest.Stage(unknown, root)) RequireNotice(ReadRequest(root), "unsupported", "unsupported-type");
            CheckOverviews(fixtures, root);
            CheckDirectoryLinks(fixtures, root, worker);
            CheckPlayback(fixtures, root, worker);

            using (var bitmap = new Bitmap(3, 2))
            {
                bitmap.Save(png, ImageFormat.Png);
                bitmap.Save(jpg, ImageFormat.Jpeg);
            }
            CheckWorkerContract(fixtures, png);
            CheckMediaSubsystem(worker, png);
            foreach (string file in new[] { png, jpg })
                using (PreviewRequest.Stage(file, root))
                {
                    var data = ReadRequest(root);
                    var image = (string)data["image"];
                    Require((int)data["width"] == 3 && (int)data["height"] == 2 &&
                        File.ReadAllBytes(Path.Combine(root, image)).SequenceEqual(File.ReadAllBytes(file)),
                        "stages the original bounded PNG/JPEG bytes with dimensions");
                }
            Require(EmptyStaging(root), "cleans up finished image assets");

            using (var cache = new PreviewImages())
            {
                using (var first = PreviewRequest.Stage(jpg, root, cache: cache))
                {
                    string name = (string)ReadRequest(root)["image"];
                    string asset = Path.Combine(root, name);
                    Require(PreviewImages.NamePattern.IsMatch(name), "HMAC staging name has the protocol shape");
                    File.Copy(jpg, sameJpg);
                    using (var second = PreviewRequest.Stage(sameJpg, root, cache: cache))
                    {
                        Require(Directory.GetFiles(root).Single() == asset, "identical bytes use one staged asset");
                        first.Dispose();
                        Require(File.Exists(asset), "replacement retains the live image lease");
                        using (var notice = second.ImageFailure(() => true))
                        {
                            var failedPath = RequestDirectories(root).Single(dir => ReadRequestDirectory(dir).ContainsKey("notice"));
                            RequireNotice(ReadRequestDirectory(failedPath), "failed", "invalid-image");
                        }
                    }
                    Require(!File.Exists(asset), "last direct-image release deletes the asset");
                }

                using (var bitmap = new Bitmap(2201, 1201, PixelFormat.Format24bppRgb))
                    bitmap.Save(large, ImageFormat.Png);
                File.Copy(large, same);
                string derivative;
                int starts = 0;
                using (var first = PreviewRequest.Stage(large, root, worker, cache: cache, begin: candidate => {
                    CheckPlaceholder(root);
                    starts++;
                }))
                {
                    var data = ReadRequest(root);
                    derivative = (string)data["image"];
                    Require(starts == 1 && derivative.EndsWith(".jpg") && (int)data["width"] == 2201 &&
                        (int)data["imageWidth"] == 2048, "opaque worker PNG stages a JPEG after prelaunch");
                }
                using (PreviewRequest.Stage(large, root, cache: cache, begin: _ => starts++))
                {
                    var data = ReadRequest(root);
                    Require(starts == 1 && (string)data["image"] == derivative && (int)data["imageWidth"] == 2048,
                        "same file version skips the worker and retains dimensions and basename");
                }
                using (PreviewRequest.Stage(same, root, worker, cache: cache, begin: _ => starts++))
                    Require(starts == 2 && (string)ReadRequest(root)["image"] == derivative,
                        "different file identity decodes again but deduplicates the identical staged asset");
                File.SetLastWriteTimeUtc(large, File.GetLastWriteTimeUtc(large).AddSeconds(-10));
                using (PreviewRequest.Stage(large, root, worker, cache: cache, begin: _ => starts++))
                    Require(starts == 3, "a new write time invalidates the derivative");
                using (PreviewRequest.Stage(large, root, worker))
                    Require((string)ReadRequest(root)["image"] != derivative, "different sessions use independent keys");
            }
            Require(EmptyStaging(root), "session close releases derivative leases");
            CheckExtendedMedia(fixtures, root, worker, png, jpg);

            File.WriteAllBytes(broken, new byte[16]);
            bool began = false;
            using (PreviewRequest.Stage(broken, root, worker, begin: candidate => { CheckPlaceholder(root); began = true; }))
            {
                Require(began && !File.Exists(Path.Combine(RequestDirectories(root).Single(), "request.tmp")),
                    "media worker starts viewer in parallel, then atomically replaces the validated placeholder even on failure");
                RequireNotice(ReadRequest(root), "failed", "media-failed");
            }
            CheckCancelled(large, root, worker, false);
            CheckCancelled(large, root, worker, true);

            var bytes = File.ReadAllBytes(png);
            var animationControl = new byte[] { 0, 0, 0, 8, 0x61, 0x63, 0x54, 0x4C, 0, 0, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0 };
            File.WriteAllBytes(png, bytes.Take(33).Concat(animationControl).Concat(bytes.Skip(33)).ToArray());
            using (PreviewRequest.Stage(png, root)) RequireNotice(ReadRequest(root), "unsupported", "unsupported-type");
            bytes[16] = 0x10;
            File.WriteAllBytes(png, bytes);
            using (PreviewRequest.Stage(png, root)) RequireNotice(ReadRequest(root), "limit", "too-many-pixels");
            using (var file = File.OpenWrite(png)) file.SetLength(MediaWorker.SourceByteLimit + 1L);
            using (PreviewRequest.Stage(png, root)) RequireNotice(ReadRequest(root), "limit", "too-large");
            Console.WriteLine("Windows preview request tests passed.");
        }
        finally
        {
            foreach (string file in new[] { md, png, jpg, unknown, config, script, env, alias, large, same, sameJpg, broken })
                File.Delete(file);
            if (Directory.Exists(root) && EmptyStaging(root))
            {
                string leases = Path.Combine(root, PreviewRequest.LeaseDirectoryName);
                if (Directory.Exists(leases)) Directory.Delete(leases);
                Directory.Delete(root);
            }
            if (!Directory.EnumerateFileSystemEntries(fixtures).Any()) Directory.Delete(fixtures);
        }
    }

    private static void CheckColdShellSelection()
    {
        const string path = @"C:\fixtures\selected.txt";
        int elapsed = 0, attempts = 0;
        var single = ShellPreviewSelection.Create(new[] { path }, null);
        var selected = ShellSelection.ReadStable(() => true, (out ShellPreviewSelection value) => {
            attempts++;
            value = elapsed >= 350 ? single : null;
            return value != null;
        }, delay => elapsed += delay);
        Require(selected != null && selected.Current == path && selected.Count == 1 && elapsed >= 350 && attempts > 1,
            "first single-file gesture survives cold Shell registration");

        var retryTimes = new List<int>();
        elapsed = 0;
        ShellSelection.ReadStable(() => true, (out ShellPreviewSelection value) => {
            retryTimes.Add(elapsed);
            value = null;
            return false;
        }, delay => elapsed += delay);
        Require(retryTimes.SequenceEqual(new[] { 0, 10, 30, 70, 150, 270, 420 }),
            "Shell retries use the bounded responsive backoff schedule");

        attempts = 0;
        Require(ShellSelection.ReadStable(() => true, (out ShellPreviewSelection value) => {
            value = null;
            attempts++;
            return true; // A view confirmed no eligible selection, not a transient miss.
        }, delay => { throw new InvalidOperationException("Confirmed empty selection must not be retried."); }) == null &&
            attempts == 1, "confirmed empty selection passes through promptly");

        bool focused = true;
        attempts = 0;
        Require(ShellSelection.ReadStable(() => focused, (out ShellPreviewSelection value) => {
            value = null;
            attempts++;
            return false;
        }, delay => { focused = false; }) == null && attempts == 1, "focus loss cancels Shell retries");
        focused = true;
        Require(ShellSelection.ReadStable(() => focused, (out ShellPreviewSelection value) => {
            value = single;
            focused = false;
            return true;
        }, delay => { }) == null, "COM result is discarded if focus moved during the read");
        int waits = 0, largestWait = 0;
        focused = true;
        attempts = 0;
        Require(ShellSelection.ReadStable(() => focused, (out ShellPreviewSelection value) => {
            value = null;
            attempts++;
            return false;
        }, delay => {
            largestWait = Math.Max(largestWait, delay);
            if (++waits == 5) focused = false;
        }) == null && largestWait <= 25 && attempts == 4,
            "later Shell retry backoff remains responsive to cancellation");
        Console.WriteLine("Cold Shell registration, confirmed empty selection and focus guards passed.");
    }

    private static void CheckOverviews(string fixtures, string root)
    {
        string folder = Directory.CreateDirectory(Path.Combine(fixtures, "overview")).FullName;
        string child = Directory.CreateDirectory(Path.Combine(folder, "child")).FullName;
        string link = Path.Combine(child, "loop"), symlink = Path.Combine(child, "alias"),
            nested = Path.Combine(child, "nested.txt"), top = Path.Combine(folder, "a.txt");
        string archive = Path.Combine(fixtures, "catalog.zip"), bad = Path.Combine(fixtures, "broken.zip");
        try
        {
            File.WriteAllText(top, "base");
            File.WriteAllText(nested, "contents");
            CreateJunction(link, folder);
            // Also exercise real symlinks where Windows grants creation to the test user.
            bool hasSymlink = CreateSymbolicLink(symlink, folder, 3);
            using (PreviewRequest.Stage(folder, root, strictAccess: true))
            {
                var data = ReadRequest(root);
                var overview = (Dictionary<string, object>)data["overview"];
                var entries = (System.Collections.ArrayList)overview["entries"];
                var row = (Dictionary<string, object>)entries[0];
                Require((bool)data["openable"] && !data.ContainsKey("editable") && !data.ContainsKey("path") &&
                    (string)overview["kind"] == "folder" && (int)overview["files"] == 2 && (int)overview["folders"] == 1 &&
                    (int)overview["bytes"] == 12 && (int)overview["skipped"] == (hasSymlink ? 2 : 1) && !(bool)overview["truncated"] &&
                    entries.Count == 2 && (string)row["name"] == "child" && (bool)row["directory"],
                    "folder totals recurse and skip junctions; visible rows are sorted top-level entries");
            }
            var limited = PreviewOverview.Folder(folder, fixtures, () => true, maxItems: 1);
            Require(limited.truncated && !limited.timedOut && limited.total == 2 && limited.entries.Count == 2, "folder item cap applies only after top level");
            var timed = PreviewOverview.Folder(folder, fixtures, () => true, milliseconds: 0);
            Require(timed.truncated && timed.timedOut && timed.total == 2 && timed.entries.Count == 2, "folder time cap applies only after top level");
            using (PreviewRequest.Stage(link, root)) RequireNotice(ReadRequest(root), "failed", "file-unavailable");
            using (PreviewRequest.Stage(Path.Combine(link, "child"), root))
                RequireNotice(ReadRequest(root), "failed", "file-unavailable");

            using (var zip = new ZipArchive(File.Create(archive), ZipArchiveMode.Create))
            {
                zip.CreateEntry("empty/");
                using (var stream = zip.CreateEntry("../never-extract.txt").Open())
                    stream.Write(new byte[4096], 0, 4096);
                for (int i = 0; i < 499; ++i) zip.CreateEntry("file-" + i);
            }
            var bytes = File.ReadAllBytes(archive);
            var second = Enumerable.Range(0, bytes.Length - 4)
                .Where(i => BitConverter.ToUInt32(bytes, i) == 0x02014b50).Skip(1).First();
            bytes[second + 8] |= 1; // Simulate an encrypted central entry; no payload must be opened.
            File.WriteAllBytes(archive, bytes);
            using (PreviewRequest.Stage(archive, root, strictAccess: true))
            {
                var data = ReadRequest(root);
                var overview = (Dictionary<string, object>)data["overview"];
                var rows = (System.Collections.ArrayList)overview["entries"];
                var entry = (Dictionary<string, object>)rows[1];
                Require((string)overview["kind"] == "zip" && (int)overview["total"] == 501 &&
                    (int)overview["folders"] == 1 && (int)overview["bytes"] == 4096 &&
                    (int)overview["packedBytes"] < 4096 && (bool)overview["listLimited"] && rows.Count == 500 &&
                    (bool)entry["encrypted"] && (string)entry["name"] == "../never-extract.txt" &&
                    Directory.GetFiles(RequestDirectories(root).Single()).Length == 1 &&
                    !File.Exists(Path.Combine(root, "never-extract.txt")), "ZIP central-only catalog, flags, and row bound");
            }
            File.WriteAllBytes(bad, bytes.Take(bytes.Length - 10).ToArray());
            using (PreviewRequest.Stage(bad, root, strictAccess: true)) RequireNotice(ReadRequest(root), "failed", "invalid-zip");
        }
        finally
        {
            if (Directory.Exists(link)) Directory.Delete(link); // Remove the junction itself, never recurse through it.
            if (Directory.Exists(symlink)) Directory.Delete(symlink);
            File.Delete(nested); File.Delete(top); Directory.Delete(child); Directory.Delete(folder);
            File.Delete(archive); File.Delete(bad);
        }
    }

    private static void CreateJunction(string link, string target)
    {
        using (var cmd = Process.Start(new ProcessStartInfo(Path.Combine(Environment.SystemDirectory, "cmd.exe"),
            "/d /c mklink /J \"" + link + "\" \"" + target + "\"") { UseShellExecute = false, CreateNoWindow = true }))
        {
            cmd.WaitForExit();
            Require(cmd.ExitCode == 0, "create a directory junction");
        }
    }

    private static Dictionary<string, object> ReadLinkedRequest(string root)
    {
        var data = ReadRequest(root);
        Require(!data.ContainsKey("editable") && !data.ContainsKey("saveMode") && !data.ContainsKey("notice") &&
            !data.ContainsKey("path") && (string)data["readOnlyReason"] == "directory-link",
            "only the read-only reason accompanies linked preview content; no source path or save flags");
        return data;
    }

    private static void CheckDirectoryLinks(string fixtures, string root, string worker)
    {
        string target = Path.Combine(fixtures, "linked-source-longer-than-alias"), link = Path.Combine(fixtures, "j");
        string dirSymlink = Path.Combine(fixtures, "dir-symlink");
        string child = Directory.CreateDirectory(Path.Combine(target, "child")).FullName;
        string md = Path.Combine(child, "note.md"), manual = Path.Combine(child, "script.ps1");
        string zip = Path.Combine(child, "archive.zip"), pdf = Path.Combine(child, "pages.pdf"), png = Path.Combine(child, "image.png");
        string fileSymlink = Path.Combine(child, "file-symlink.md");
        string selected = Path.Combine(link, "child", "note.md");
        bool madeFileSymlink = false, madeDirSymlink = false;
        try
        {
            File.WriteAllText(md, "# Linked note");
            File.WriteAllText(manual, "Write-Output 'linked'");
            CreateJunction(link, target);

            Require(PreviewRequest.IsLocalTarget(selected) && PreviewCli.LocalPath(selected) == selected,
                "Explorer and CLI admit the same selected file for validation by Stage");
            foreach (bool strict in new[] { false, true })
            using (var request = PreviewRequest.Stage(selected, root, strictAccess: strict))
            {
                Require((string)ReadLinkedRequest(root)["body"] == "# Linked note", "read Markdown through a junction");
                string directory = Path.GetDirectoryName(request.RequestPath), save = Path.Combine(directory, "save.json");
                File.WriteAllText(save, "{\"revision\":1,\"body\":\"must not write\"}");
                request.CheckSave();
                Require(File.Exists(save) && !request.Has("save-result.json") && File.ReadAllText(md) == "# Linked note",
                    "a linked request has no edit session and ignores injected saves");
            }
            using (PreviewRequest.Stage(Path.Combine(link, "child", "script.ps1"), root, strictAccess: true))
                Require(ReadLinkedRequest(root).ContainsKey("body"), "manual-save file types are also read-only");
            using (PreviewRequest.Stage(md, root))
            {
                var direct = ReadRequest(root);
                Require((bool)direct["editable"] && !direct.ContainsKey("readOnlyReason"), "direct path remains editable");
            }

            using (var archive = new ZipArchive(File.Create(zip), ZipArchiveMode.Create))
                archive.CreateEntry("item.txt");
            using (PreviewRequest.Stage(Path.Combine(link, "child", "archive.zip"), root, strictAccess: true))
                Require(ReadLinkedRequest(root).ContainsKey("overview"), "archive catalog reads through a junction");

            using (var bitmap = new Bitmap(3, 2)) bitmap.Save(png, ImageFormat.Png);
            using (PreviewRequest.Stage(Path.Combine(link, "child", "image.png"), root))
                Require(ReadLinkedRequest(root).ContainsKey("image"), "image bytes stage through a junction");

            WritePdf(pdf, 96);
            using (var request = PreviewRequest.Stage(Path.Combine(link, "child", "pages.pdf"), root, worker, strictAccess: true))
            {
                var data = ReadLinkedRequest(root);
                Require((int)data["pageCount"] == 2 && (bool)data["pdfText"], "linked PDF renders with native worker");
                CheckPdfPaging(request, root, pdf, (string)data["image"], worker);
            }

            madeFileSymlink = CreateSymbolicLink(fileSymlink, md, 2) || CreateSymbolicLink(fileSymlink, md, 0);
            madeDirSymlink = CreateSymbolicLink(dirSymlink, target, 3) || CreateSymbolicLink(dirSymlink, target, 1);
            if (madeFileSymlink)
                foreach (string path in new[] { fileSymlink, Path.Combine(link, "child", "file-symlink.md") })
                {
                    using (PreviewRequest.Stage(path, root)) RequireNotice(ReadRequest(root), "failed", "file-unavailable");
                    Reject(() => PreviewRequest.Stage(path, root, strictAccess: true), "strict access rejects file symlinks");
                }
            if (madeDirSymlink)
            {
                using (PreviewRequest.Stage(dirSymlink, root)) RequireNotice(ReadRequest(root), "failed", "file-unavailable");
                using (PreviewRequest.Stage(Path.Combine(dirSymlink, "child", "note.md"), root, strictAccess: true))
                    Require((string)ReadLinkedRequest(root)["body"] == "# Linked note", "read through a local directory symlink");
            }
            if (!madeFileSymlink || !madeDirSymlink) Console.WriteLine("Some symbolic-link fixtures were not available.");

            File.SetAttributes(md, FileAttributes.Offline);
            using (PreviewRequest.Stage(selected, root)) RequireNotice(ReadRequest(root), "limit", "cloud-only");
            Reject(() => PreviewRequest.Stage(selected, root, strictAccess: true), "strict access rejects offline linked files");
            File.SetAttributes(md, FileAttributes.Normal);
            using (File.Open(md, FileMode.Open, FileAccess.ReadWrite, FileShare.None))
                Reject(() => PreviewRequest.Stage(selected, root, strictAccess: true), "strict access rejects unreadable linked files");

            // Even if the new name resolves to the same original file, an edit
            // started through an ordinary path may not save through a junction.
            string moved = Path.Combine(target, "moved");
            using (var request = PreviewRequest.Stage(md, root))
            {
                Directory.Move(child, moved);
                try
                {
                    CreateJunction(child, moved);
                    Require(Save(request, 1, "must not write") == "conflict" &&
                        File.ReadAllText(Path.Combine(moved, "note.md")) == "# Linked note", "save revalidates the original path");
                }
                finally
                {
                    if (Directory.Exists(child)) Directory.Delete(child);
                    Directory.Move(moved, child);
                }
            }
        }
        finally
        {
            if (madeFileSymlink) File.Delete(fileSymlink);
            if (madeDirSymlink) Directory.Delete(dirSymlink);
            if (Directory.Exists(link)) Directory.Delete(link);
            foreach (string file in new[] { md, manual, zip, pdf, png }) File.Delete(file);
            Directory.Delete(child);
            Directory.Delete(target);
        }
    }

    private static void CheckPlayback(string fixtures, string root, string worker)
    {
        string wave = Path.Combine(fixtures, "sound.wav"), video = Path.Combine(fixtures, "clip.mp4");
        string poster = Path.Combine(fixtures, "poster.jpg"), disguised = Path.Combine(fixtures, "playlist.mp4");
        try
        {
            using (var wav = new BinaryWriter(File.Create(wave)))
            {
                wav.Write(Encoding.ASCII.GetBytes("RIFF")); wav.Write(16036);
                wav.Write(Encoding.ASCII.GetBytes("WAVEfmt ")); wav.Write(16);
                wav.Write((short)1); wav.Write((short)1); wav.Write(8000); wav.Write(16000);
                wav.Write((short)2); wav.Write((short)16); wav.Write(Encoding.ASCII.GetBytes("data")); wav.Write(16000);
                for (int n = 0; n < 8000; n++) wav.Write((short)(Math.Sin(n * (2 * Math.PI * 440 / 8000)) * 4000));
            }
            // Synthetic 64x64, 1 s solid-blue H.264/MP4 fixture; no runtime encoder dependency.
            File.WriteAllBytes(video, Convert.FromBase64String(
                "AAAAIGZ0eXBpc29tAAACAGlzb21pc28yYXZjMW1wNDEAAAAIZnJlZQAAAP9tZGF0AAAAJ2WIhAS//ujJ/MsteeZ1GomWWg+VpxzC" +
                "PR0j/rkHZkvIIcFZB4uJwQAAAAtBmjsQX//+2qajQAAAAA5Bmk8IZMphBf/+2qajQQAAAA9BmnJ4Q8mUwIL//tqmo0AAAAAPQZqS" +
                "eEPJlMCC//7apqNBAAAAD0GasnhDyZTAgv/+2qajQQAAAA9BmtJ4Q8mUwIL//tqmo0EAAAAPQZryeEPJlMCC//7apqNBAAAAD0Gb" +
                "EnhDyZTAgv/+2qajQAAAAA9BmzJ4Q8mUwIL//tqmo0AAAAAPQZtSeEPJlMCC//7apqNBAAAAD0GbcnhDyZTAgv/+2qajQAAAA1lt" +
                "b292AAAAbG12aGQAAAAAAAAAAAAAAAAAAAPoAAAD6AABAAABAAAAAAAAAAAAAAAAAQAAAAAAAAAAAAAAAAAAAAEAAAAAAAAAAAAA" +
                "AAAAAEAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAAACAAAChHRyYWsAAABcdGtoZAAAAAMAAAAAAAAAAAAAAAEAAAAAAAAD" +
                "6AAAAAAAAAAAAAAAAAAAAAAAAQAAAAAAAAAAAAAAAAAAAAEAAAAAAAAAAAAAAAAAAEAAAAAAQAAAAEAAAAAAACRlZHRzAAAAHGVs" +
                "c3QAAAAAAAAAAQAAA+gAAAAAAAEAAAAAAfxtZGlhAAAAIG1kaGQAAAAAAAAAAAAAAAAAADAAAAAwAFXEAAAAAAAtaGRscgAAAAAA" +
                "AAAAdmlkZQAAAAAAAAAAAAAAAFZpZGVvSGFuZGxlcgAAAAGnbWluZgAAABR2bWhkAAAAAQAAAAAAAAAAAAAAJGRpbmYAAAAcZHJl" +
                "ZgAAAAAAAAABAAAADHVybCAAAAABAAABZ3N0YmwAAAC/c3RzZAAAAAAAAAABAAAAr2F2YzEAAAAAAAAAAQAAAAAAAAAAAAAAAAAA" +
                "AAAAQABAAEgAAABIAAAAAAAAAAEVTGF2YzYyLjExLjEwMCBsaWJ4MjY0AAAAAAAAAAAAAAAY//8AAAA1YXZjQwFkAAr/4QAYZ2QA" +
                "CqyyCE2AiAAAAwAIAAADAMR4kTJAAQAGaOvDyyLA/fj4AAAAABBwYXNwAAAAAQAAAAEAAAAUYnRydAAAAAAAAAe4AAAAAAAAABhz" +
                "dHRzAAAAAAAAAAEAAAAMAAAEAAAAABRzdHNzAAAAAAAAAAEAAAABAAAAHHN0c2MAAAAAAAAAAQAAAAEAAAAMAAAAAQAAAERzdHN6" +
                "AAAAAAAAAAAAAAAMAAAAKwAAAA8AAAASAAAAEwAAABMAAAATAAAAEwAAABMAAAATAAAAEwAAABMAAAATAAAAFHN0Y28AAAAAAAAA" +
                "AQAAADAAAABhdWR0YQAAAFltZXRhAAAAAAAAACFoZGxyAAAAAAAAAABtZGlyYXBwbAAAAAAAAAAAAAAAACxpbHN0AAAAJKl0b28A" +
                "AAAcZGF0YQAAAAEAAAAATGF2ZjYyLjMuMTAw"));
            foreach (var source in new[] { wave, video })
            {
                string asset;
                using (var wake = new AutoResetEvent(false))
                using (var request = PreviewRequest.Stage(source, root, worker))
                {
                    var data = ReadRequest(root);
                    var media = (Dictionary<string, object>)data["media"];
                    asset = Path.Combine(Path.GetDirectoryName(request.RequestPath), (string)media["asset"]);
                    bool isVideo = source == video;
                    Require((string)media["asset"] == (isVideo ? "media.mp4" : "media.wav") &&
                        (string)media["kind"] == (isVideo ? "video" : "audio") && (int)media["durationMs"] == 1000 &&
                        (int)media["width"] == (isVideo ? 64 : 0) && !data.ContainsKey("path") &&
                        !data.ContainsKey("editable") && File.ReadAllBytes(asset).SequenceEqual(File.ReadAllBytes(source)),
                        "playback request exposes only a bounded read-only staging asset and metadata");
                    Reject(() => { using (File.OpenWrite(asset)) { } }, "hold the staged file read-only for playback");
                    if (isVideo)
                    {
                        Require((bool)data["videoFrame"], "playable video advertises frame operations");
                        WriteSessionFile(request, "ready", "");
                        WriteSessionFile(request, "video-frame.json", "{\"revision\":1,\"positionMs\":550}");
                        Require(SpinWait.SpinUntil(() => {
                            request.CheckVideoFrame(() => true);
                            return request.Has("video-frame-result.json");
                        }, 4000), "exact frame session replied");
                        var frame = ReadSessionFile(request, "video-frame-result.json");
                        Require((string)frame["status"] == "ok" && (int)frame["positionMs"] == 550 &&
                            Convert.ToInt64(frame["frameTime100ns"]) == 5000000L && (int)frame["nextPositionMs"] == 584 &&
                            !frame.ContainsKey("clipboardStatus"), "extract the current decoded frame rather than the poster: " +
                            new JavaScriptSerializer().Serialize(frame));
                        using (var decoded = new Bitmap(Path.Combine(Path.GetDirectoryName(request.RequestPath), (string)frame["asset"])))
                            Require(decoded.Width == 64 && decoded.GetPixel(16, 16).B > 180, "frame is a valid JPEG raster");
                        WriteSessionFile(request, "video-frame.json", "{\"revision\":2,\"positionMs\":1001,\"copyToClipboard\":true}");
                        request.CheckVideoFrame(() => true);
                        Require((string)ReadSessionFile(request, "video-frame-result.json")["status"] == "invalid",
                            "out-of-range position is rejected before invoking a clipboard worker");
                    }
                    else
                    {
                        byte[] before = File.ReadAllBytes(source), changed = (byte[])before.Clone();
                        changed[changed.Length - 1] ^= 1;
                        WriteSessionFile(request, "ready", "");
                        request.Watch(() => wake.Set());
                        try
                        {
                            File.WriteAllBytes(source, changed);
                            File.SetLastWriteTimeUtc(source, DateTime.UtcNow.AddSeconds(1));
                            var result = WaitSourceChange(request, wake, 4000);
                            Require(result != null && (string)result["status"] == "changed" &&
                                File.ReadAllBytes(asset).SequenceEqual(before), "changing the original leaves active audio isolated");
                            using (var next = AcceptReplacement(request, worker, OfferReplacement(request, worker, "reload", "{\"revision\":1}", "ok")))
                            {
                                string updated = Path.Combine(Path.GetDirectoryName(next.RequestPath), "media.wav");
                                Require(File.ReadAllBytes(updated).SequenceEqual(changed), "reload stages the updated audio stream");
                            }
                        }
                        finally { File.WriteAllBytes(source, before); }
                    }
                }
                Require(!File.Exists(asset), "closed playback releases and removes the staging file");
                using (File.Open(source, FileMode.Open, FileAccess.ReadWrite, FileShare.None)) { }
            }
            File.SetAttributes(wave, FileAttributes.ReadOnly);
            try
            {
                using (var request = PreviewRequest.Stage(wave, root, worker))
                {
                    var media = (Dictionary<string, object>)ReadRequest(root)["media"];
                    string asset = Path.Combine(Path.GetDirectoryName(request.RequestPath), (string)media["asset"]);
                    Require(File.ReadAllBytes(asset).SequenceEqual(File.ReadAllBytes(wave)) &&
                        (File.GetAttributes(asset) & FileAttributes.ReadOnly) == 0,
                        "bounded staging copies only the payload and leaves source attributes unchanged");
                    Require((File.GetAttributes(wave) & FileAttributes.ReadOnly) != 0, "source stays read-only");
                }
            }
            finally { File.SetAttributes(wave, FileAttributes.Normal); }
            string kind;
            var metadata = new Dictionary<string, object>();
            Require(MediaWorker.Prepare(worker, "poster", video, poster, () => true, metadata, out kind) == null &&
                kind == "jpg" && (int)metadata["width"] == 64 && File.Exists(poster), "native MP4 poster extraction");
            CheckNestedArchive(fixtures, root, worker, new[] { wave, video }, new[] { "media", "videoFrame" });
            File.WriteAllText(disguised, "#EXTM3U\nhttps://example.invalid/remote.mp4");
            using (PreviewRequest.Stage(disguised, root, worker))
                RequireNotice(ReadRequest(root), "failed", "media-failed");
            byte[] external = File.ReadAllBytes(video);
            int trackRef = Enumerable.Range(0, external.Length - 8).First(i => Encoding.ASCII.GetString(external, i, 4) == "url ");
            external[trackRef + 7] = 0;
            File.WriteAllBytes(disguised, external);
            using (PreviewRequest.Stage(disguised, root, worker))
                RequireNotice(ReadRequest(root), "failed", "media-failed");
            using (var large = File.OpenWrite(wave)) large.SetLength(MediaWorker.PlaybackByteLimit + 1L);
            using (PreviewRequest.Stage(wave, root, worker)) RequireNotice(ReadRequest(root), "limit", "too-large");
        }
        finally { foreach (var path in new[] { wave, video, poster, disguised }) File.Delete(path); }
    }

    private static void CheckPdfPaging(PreviewRequest request, string root, string pdf, string first, string worker)
    {
        var directory = Path.GetDirectoryName(request.RequestPath);
        string command = Path.Combine(directory, "pdf-page.json"), result = Path.Combine(directory, "pdf-page-result.json");
        string direct = Path.Combine(Path.GetDirectoryName(pdf), "pdf-direct.png");
        var serializer = new JavaScriptSerializer();
        Func<int, int, Dictionary<string, object>> send = (revision, page) => {
            File.WriteAllText(command, serializer.Serialize(new { revision, page }));
            request.CheckPdfPage();
            return serializer.Deserialize<Dictionary<string, object>>(File.ReadAllText(result));
        };
        try
        {
            File.WriteAllText(command, "{\"revision\":1,\"page\":2}");
            request.CheckPdfPage();
            Require(!File.Exists(result), "PDF command requires a ready request");
            File.WriteAllText(Path.Combine(directory, "ready"), "");
            var reply = send(1, 2);
            string textReply = Path.Combine(directory, "pdf-text-result.json");
            Require(!File.Exists(textReply), "text is not extracted during raster staging or paging");
            SendPdfText(directory, 1);
            request.CheckPdfPage();
            var empty = WaitPdfText(directory, 1);
            Require((string)empty["status"] == "empty" && !empty.ContainsKey("text"), "image-only PDF has no selectable text");
            string second = (string)reply["image"];
            Require((string)reply["status"] == "ok" && (int)reply["revision"] == 1 && (int)reply["page"] == 2 &&
                (int)reply["pageCount"] == 2 && (int)reply["width"] == 96 && second != first &&
                !reply.ContainsKey("path") && File.Exists(Path.Combine(root, second)), "page and new image published together");
            Require((string)send(2, 3)["status"] == "invalid" && !send(2, 1).ContainsKey("image"), "range and duplicate revision rejected");
            Require((string)send(3, 1)["image"] == first && (string)send(4, 2)["image"] == second,
                "page cache retains distinct images for repeated turns");
            string kind;
            var data = new Dictionary<string, object>();
            Require(MediaWorker.Prepare(worker, "pdf", pdf, direct, () => true, data, out kind, page: 2) == null &&
                (int)data["pageCount"] == 2 && File.ReadAllBytes(direct).SequenceEqual(File.ReadAllBytes(Path.Combine(root, second))),
                "direct --page 2 produces the same distinct raster");
            File.Delete(direct);
            Require(MediaWorker.Prepare(worker, "pdf", pdf, direct, () => true, data, out kind, page: 3) == "invalid-pdf" &&
                !File.Exists(direct), "native worker rejects nonexistent page without output");
            var stamp = File.GetLastWriteTimeUtc(pdf);
            try
            {
                File.SetLastWriteTimeUtc(pdf, stamp.AddMinutes(-1));
                Require((string)send(5, 1)["status"] == "failed", "a changed original invalidates a pending page request");
            }
            finally { File.SetLastWriteTimeUtc(pdf, stamp); }
            File.WriteAllText(Path.Combine(directory, "closed"), "");
            Require((int)send(6, 1)["revision"] == 5, "closed viewers cannot request PDF pages");
        }
        finally { File.Delete(direct); }
    }

    private static void SendPdfText(string directory, long revision)
    {
        string temporary = Path.Combine(directory, "pdf-text.tmp");
        File.WriteAllText(temporary, new JavaScriptSerializer().Serialize(new { revision }));
        File.Move(temporary, Path.Combine(directory, "pdf-text.json"));
    }

    private static Dictionary<string, object> WaitPdfText(string directory, long revision)
    {
        string result = Path.Combine(directory, "pdf-text-result.json");
        var serializer = new JavaScriptSerializer();
        Dictionary<string, object> reply = null;
        Require(SpinWait.SpinUntil(() => {
            if (!File.Exists(result)) return false;
            try
            {
                using (var input = new FileStream(result, FileMode.Open, FileAccess.Read, FileShare.Read | FileShare.Delete))
                using (var reader = new StreamReader(input))
                {
                    Require(input.Length <= PreviewRequest.PdfTextReplyLimit, "PDF reply size bound");
                    reply = serializer.Deserialize<Dictionary<string, object>>(reader.ReadToEnd());
                    return Convert.ToInt64(reply["revision"]) == revision;
                }
            }
            catch (IOException) { return false; }
        }, 3500), "PDF text result revision " + revision);
        return reply;
    }

    private static void WriteTextPdf(string path, string content)
    {
        WritePdfObjects(path, new[] {
            "<< /Type /Catalog /Pages 2 0 R >>",
            "<< /Type /Pages /Count 1 /Kids [3 0 R] >>",
            "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 800 2200] /Resources << /Font << /F1 4 0 R >> >> /Contents 5 0 R >>",
            "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>",
            PdfStream(content)
        });
    }

    private static void CheckPdfText(string path, string root, string worker)
    {
        WriteTextPdf(path, "BT /F1 12 Tf 16 30 Td (Selectable PDF text) Tj ET");
        using (var request = PreviewRequest.Stage(path, root, worker))
        {
            var data = ReadRequest(root);
            Require((int)data["pageCount"] == 1 && (int)data["page"] == 1 && (bool)data["pdfText"],
                "a single-page PDF can request its selectable text");
            string directory = Path.GetDirectoryName(request.RequestPath);
            string command = Path.Combine(directory, "pdf-text.json"), result = Path.Combine(directory, "pdf-text-result.json");
            SendPdfText(directory, 1);
            request.CheckPdfPage();
            Require(!File.Exists(result), "PDF text waits for a ready request");
            File.WriteAllText(Path.Combine(directory, "ready"), "");
            request.CheckPdfPage();
            var reply = WaitPdfText(directory, 1);
            Require((string)reply["status"] == "ok" && ((string)reply["text"]).Trim() == "Selectable PDF text" && reply.Count == 3,
                "return only revision, status and PDF content, not metadata or raster OCR");
            Require(!File.Exists(command) && !File.Exists(Path.Combine(directory, "pdf-text-result.tmp")),
                "publish the completed text atomically");
            File.WriteAllText(command, "{\"revision\":2,\"page\":2}");
            request.CheckPdfPage();
            reply = WaitPdfText(directory, 2);
            Require((string)reply["status"] == "invalid" && reply.Count == 2, "reject a malformed command with a usable revision");
            SendPdfText(directory, 1);
            request.CheckPdfPage();
            Require(!File.Exists(command) && (string)WaitPdfText(directory, 2)["status"] == "invalid",
                "reject a stale command without overwriting a newer reply");
            File.WriteAllText(command, "{\"revision\":3}" + new string(' ', 256));
            request.CheckPdfPage();
            Require(!File.Exists(command) && (string)WaitPdfText(directory, 2)["status"] == "invalid",
                "reject an oversized command without consuming its revision");
            var stamp = File.GetLastWriteTimeUtc(path);
            try
            {
                File.SetLastWriteTimeUtc(path, stamp.AddMinutes(-1));
                SendPdfText(directory, 3);
                request.CheckPdfPage();
                reply = WaitPdfText(directory, 3);
                Require((string)reply["status"] == "failed" && !reply.ContainsKey("text"), "reject a changed original");
            }
            finally { File.SetLastWriteTimeUtc(path, stamp); }
            SendPdfText(directory, 4);
            request.CheckPdfPage();
            Require((string)WaitPdfText(directory, 4)["status"] == "ok", "a failed extraction can be retried");
        }

        string lines = String.Join("\n", Enumerable.Range(0, 200).Select(i => "(" + i + " " +
            String.Concat(Enumerable.Repeat("Selectable PDF text ", 5)) + ") Tj T*"));
        WriteTextPdf(path, "BT /F1 8 Tf 10 TL 16 2100 Td\n" + lines + "\nET");
        using (var request = PreviewRequest.Stage(path, root, worker))
        {
            string directory = Path.GetDirectoryName(request.RequestPath);
            File.WriteAllText(Path.Combine(directory, "ready"), "");
            SendPdfText(directory, 1);
            request.CheckPdfPage();
            var reply = WaitPdfText(directory, 1);
            Require((string)reply["status"] == "truncated" && ((string)reply["text"]).Length == PreviewRequest.PdfTextLimit,
                "native extraction detects and labels a bounded text prefix");
        }
    }

    private static void CheckPdfTextCleanup(string path, string root, string worker)
    {
        using (var cache = new PreviewImages())
        {
            using (PreviewRequest.Stage(path, root, worker, cache: cache)) { }
            using (var request = PreviewRequest.Stage(path, root, typeof(RequestTests).Assembly.Location, cache: cache))
            {
                string directory = Path.GetDirectoryName(request.RequestPath), scratch = Path.Combine(directory, "pdf-text-data.tmp");
                File.WriteAllText(Path.Combine(directory, "ready"), "");
                SendPdfText(directory, 1);
                request.CheckPdfPage();
                Require(SpinWait.SpinUntil(() => File.Exists(scratch), 1500), "worker holds exclusive scratch handle");
                SendPdfText(directory, 2);
                request.CheckPdfPage();
                Require(File.Exists(Path.Combine(directory, "pdf-text.json")), "a retry waits behind its active extraction");
                var reply = WaitPdfText(directory, 1);
                Require((string)reply["status"] == "timeout" && !reply.ContainsKey("text"), "distinguish worker timeout from no text");
                request.CheckPdfPage();
                Require(SpinWait.SpinUntil(() => File.Exists(scratch), 1500), "retry starts a new extraction");
                request.Dispose();
                Require(!Directory.Exists(directory), "close waits for worker handles before deleting the request");
            }
        }
    }

    private static void RunWorkerFixture(string[] args)
    {
        if (args[0] == "webp" || args[0] == "probe-or-poster") { Thread.Sleep(5000); return; }
        if (args[0] == "pdf-text")
        {
            using (File.Create(args[2])) Thread.Sleep(5000);
            return;
        }
        File.Copy(args[1], args[2]);
        string suffix = args[0] == "bmp" ? ",\"format\":\"jpg\"" : "";
        Console.WriteLine("{\"width\":3,\"height\":2,\"imageWidth\":3,\"imageHeight\":2" + suffix + "}");
    }

    private static void CheckWorkerContract(string fixtures, string png)
    {
        string output = Path.Combine(fixtures, "worker.tmp"), exe = typeof(RequestTests).Assembly.Location, kind;
        var data = new Dictionary<string, object>();
        try
        {
            Require(MediaWorker.Prepare(exe, "png", png, output, () => true, data, out kind) == null &&
                kind == "png", "older worker JSON without format uses its original raster type");
            File.Delete(output);
            var deadline = Stopwatch.StartNew();
            int duration;
            Require(MediaWorker.Probe(exe, png, "mp4", "video", () => true, data, null, out duration, output) == "timeout" &&
                deadline.ElapsedMilliseconds < 2300 && !data.ContainsKey("media"), "wedged playback probe is killed without publishing media");
            Require(MediaWorker.Prepare(exe, "bmp", png, output, () => true, data, out kind) == "invalid-image",
                "format claims must match the actual raster");
            File.Delete(output);
            using (var cancel = new ManualResetEvent(false))
            {
                var clock = Stopwatch.StartNew();
                string failure = MediaWorker.Prepare(exe, "webp", png, output, () => !cancel.WaitOne(0),
                    data, out kind, () => ThreadPool.QueueUserWorkItem(_ => {
                        Thread.Sleep(50);
                        cancel.Set();
                    }), new[] { cancel });
                Require(failure == "invalid-image" && clock.ElapsedMilliseconds < 1700,
                    "cancellation wakes the worker wait without reaching its timeout");
            }
        }
        finally { File.Delete(output); }
    }

    private static void CheckMediaSubsystem(string worker, string png)
    {
        using (var pe = new BinaryReader(File.OpenRead(worker)))
        {
            pe.BaseStream.Position = 0x3c;
            pe.BaseStream.Position = pe.ReadInt32();
            Require(pe.ReadUInt32() == 0x4550, "valid media PE signature");
            pe.BaseStream.Position += 20 + 68;
            Require(pe.ReadUInt16() == 2, "FlashPeekMedia uses IMAGE_SUBSYSTEM_WINDOWS_GUI");
        }
        using (var process = Process.Start(new ProcessStartInfo(typeof(RequestTests).Assembly.Location,
            "--media-pipes \"" + worker + "\" \"" + png + "\"")
        {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true
        }))
        {
            try
            {
                Require(process.WaitForExit(10000), "detached media parent exits");
                Require(process.ExitCode == 0, "detached media parent: " + process.StandardError.ReadToEnd());
                Console.Write(process.StandardOutput.ReadToEnd());
            }
            finally { if (!process.HasExited) process.Kill(); }
        }
    }

    private static Process StartMediaWithPipes(string worker, string args)
    {
        // Intentionally omit CreateNoWindow. The executable's own subsystem,
        // not a special flag in the product parent, must prevent a console.
        return Process.Start(new ProcessStartInfo(worker, args) {
            UseShellExecute = false, RedirectStandardOutput = true, RedirectStandardError = true
        });
    }

    private static void CheckDetachedMediaPipes(string worker, string png)
    {
        FreeConsole(); // Also works when an enclosing test terminal forces a pseudoconsole.
        Require(GetConsoleCP() == 0, "test parent has no console to inherit");
        string output = png + ".rendered", gzip = png + ".gz";
        try
        {
            using (var process = StartMediaWithPipes(worker, "png \"" + png + "\" \"" + output + "\""))
            {
                var result = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(process.StandardOutput.ReadToEnd());
                Require(process.WaitForExit(3000) && process.ExitCode == 0 && (int)result["width"] == 3 &&
                    process.StandardError.ReadToEnd() == "", "redirected JSON stdout");
            }
            using (var process = StartMediaWithPipes(worker, "png \"" + png + ".missing\" \"" + output + "\""))
            {
                string error = process.StandardError.ReadToEnd();
                Require(process.WaitForExit(3000) && process.ExitCode == 1 && error.StartsWith("FlashPeekMedia error ") &&
                    process.StandardOutput.ReadToEnd() == "", "redirected diagnostic stderr");
            }
            if (File.Exists(Path.Combine(Environment.SystemDirectory, "archiveint.dll")))
            {
                var expected = new byte[128 * 1024];
                for (int i = 0; i < expected.Length; ++i) expected[i] = (byte)i;
                using (var zipped = new GZipStream(File.Create(gzip), CompressionMode.Compress))
                    zipped.Write(expected, 0, expected.Length);
                using (var process = StartMediaWithPipes(worker, "archive-raw \"" + gzip + "\" gz"))
                using (var stdout = new MemoryStream())
                {
                    // Stdout backpressure keeps the helper alive without
                    // adding a special sleep or test mode to the product.
                    Thread.Sleep(80);
                    Require(!process.HasExited, "binary-pipe helper remains alive for the console probe");
                    bool attached = AttachConsole((uint)process.Id);
                    int error = System.Runtime.InteropServices.Marshal.GetLastWin32Error();
                    if (attached) FreeConsole();
                    Require(!attached && error == 6, "the live worker has no console (ERROR_INVALID_HANDLE)");
                    process.StandardOutput.BaseStream.CopyTo(stdout);
                    Require(process.WaitForExit(3000) && process.ExitCode == 0 && expected.SequenceEqual(stdout.ToArray()) &&
                        process.StandardError.ReadToEnd() == "", "redirected binary stdout is byte-exact");
                }
                Console.WriteLine("FlashPeekMedia: Windows GUI; no console/conhost; JSON and binary stdout, stderr verified.");
            }
            else Console.WriteLine("FlashPeekMedia: Windows GUI; redirected JSON stdout and stderr verified (archive API unavailable).");
        }
        finally { File.Delete(output); File.Delete(gzip); }
    }

    [System.Runtime.InteropServices.DllImport("kernel32.dll", SetLastError = true)]
    private static extern bool AttachConsole(uint processId);
    [System.Runtime.InteropServices.DllImport("kernel32.dll")]
    private static extern bool FreeConsole();
    [System.Runtime.InteropServices.DllImport("kernel32.dll")]
    private static extern uint GetConsoleCP();

    private static void CheckExtendedMedia(string fixtures, string root, string worker, string png, string jpg)
    {
        var media = Path.Combine(fixtures, "media");
        Directory.CreateDirectory(media);
        try
        {
            var webp = Path.Combine(media, "sample.webp");
            var bmp = Path.Combine(media, "sample.bmp");
            var gif = Path.Combine(media, "sample.gif");
            var ico = Path.Combine(media, "sample.ico");
            var tif = Path.Combine(media, "sample.tif");
            var tiff = Path.Combine(media, "sample.tiff");
            var jpeg = Path.Combine(media, "photo.jpeg");
            var pdf = Path.Combine(media, "document.pdf");
            File.WriteAllBytes(webp, Convert.FromBase64String("UklGRhwAAABXRUJQVlA4TA8AAAAvAkAAAAcQ/Y/+ByKi/wEA"));
            using (var bitmap = new Bitmap(3, 2, PixelFormat.Format24bppRgb))
            {
                bitmap.Save(bmp, ImageFormat.Bmp);
                bitmap.Save(gif, ImageFormat.Gif);
                bitmap.Save(tif, ImageFormat.Tiff);
            }
            File.Copy(tif, tiff);
            var iconFrame = File.ReadAllBytes(png);
            using (var icon = new BinaryWriter(File.Create(ico)))
            {
                icon.Write(new byte[] { 0, 0, 1, 0, 1, 0, 3, 2, 0, 0, 1, 0, 32, 0 });
                icon.Write(iconFrame.Length);
                icon.Write(22);
                icon.Write(iconFrame);
            }
            foreach (var image in new[] { webp, bmp, gif, ico, tif, tiff })
            {
                bool began = false;
                using (PreviewRequest.Stage(image, root, worker, begin: _ => { CheckPlaceholder(root); began = true; }))
                {
                    var data = ReadRequest(root);
                    object raster;
                    if (!data.TryGetValue("image", out raster) && image == webp)
                    {
                        bool classMissing;
                        string diagnostic = DiagnoseWebpCodec(media, webp, worker, "webp", out classMissing);
                        if (classMissing && AllowMissingHostedWebpCodec())
                        {
                            Require(began, "WebP used the shared prelaunch protocol");
                            RequireNotice(data, "failed", "invalid-image");
                            Console.WriteLine("Static WebP decode not exercised: WIC class is unregistered. " + diagnostic);
                            continue;
                        }
                        Require(false, "static WebP staging failed: " + diagnostic + "; " + new JavaScriptSerializer().Serialize(data));
                    }
                    Require(began && raster is string && ((string)raster).EndsWith(image == ico ? ".png" : ".jpg") &&
                        (int)data["width"] == 3 &&
                        (int)data["height"] == 2 && (int)data["imageWidth"] == 3 && !data.ContainsKey("pageCount"),
                        Path.GetExtension(image) + " stages a worker raster with the shared prelaunch protocol");
                }
            }
            using (var bitmap = new Bitmap(2600, 1800, PixelFormat.Format24bppRgb))
                bitmap.Save(bmp, ImageFormat.Bmp);
            Require(new FileInfo(bmp).Length > PreviewImages.ByteLimit, "large BMP exercises the independent source cap");
            using (PreviewRequest.Stage(bmp, root, worker))
            {
                var data = ReadRequest(root);
                Require((int)data["width"] == 2600 && (int)data["imageWidth"] <= 2048,
                    "a source beyond the staged byte cap still renders within the raster cap");
            }

            using (var bitmap = new Bitmap(6000, 4000)) bitmap.Save(jpeg, ImageFormat.Jpeg);
            using (PreviewRequest.Stage(jpeg, root, worker))
            {
                var data = ReadRequest(root);
                Require(((string)data["image"]).EndsWith(".jpg") && (int)data["width"] == 6000 &&
                    (int)data["height"] == 4000 && (int)data["imageWidth"] == 2048 && (int)data["imageHeight"] == 1365,
                    "24 MP JPEG is reduced without clamping its display dimensions");
            }
            var smallJpeg = File.ReadAllBytes(jpg);
            CheckExif(jpeg, smallJpeg, root, worker);
            using (var stream = File.Create(jpeg))
            {
                stream.Write(smallJpeg, 0, 2);
                var app = new byte[65537];
                app[0] = 0xff; app[1] = 0xef; app[2] = 0xff; app[3] = 0xff;
                stream.Write(app, 0, app.Length);
                stream.Write(app, 0, app.Length);
                stream.Write(smallJpeg, 2, smallJpeg.Length - 2);
            }
            using (PreviewRequest.Stage(jpeg, root, worker))
            {
                var data = ReadRequest(root);
                Require((int)data["imageWidth"] == 3 && (int)data["imageHeight"] == 2,
                    "JPEG with a frame beyond the header probe routes through the worker instead of direct copy");
            }

            WritePdf(pdf, 3375);
            bool pdfBegan = false;
            using (var cache = new PreviewImages())
            {
                string name;
                using (var request = PreviewRequest.Stage(pdf, root, worker, cache: cache, begin: _ => {
                    CheckPlaceholder(root); pdfBegan = true;
                }))
                {
                    var data = ReadRequest(root);
                    name = (string)data["image"];
                    Require(pdfBegan && name.EndsWith(".jpg") && (int)data["pageCount"] == 2 && (int)data["page"] == 1 &&
                        (int)data["width"] == 4500 && (int)data["height"] == 3000 &&
                        (int)data["imageWidth"] == 2048 && (int)data["imageHeight"] == 1365,
                        "first PDF page renders to a bounded PNG, retaining display DIPs and page count");
                    CheckPdfPaging(request, root, pdf, name, worker);
                }
                using (PreviewRequest.Stage(pdf, root, cache: cache))
                {
                    var data = ReadRequest(root);
                    Require((string)data["image"] == name && (int)data["pageCount"] == 2 && !data.ContainsKey("pdfText"),
                        "cached PDF retains page count without advertising a missing text worker");
                    cache.ClearIdleCache();
                    Require(File.Exists(Path.Combine(root, name)), "cache eviction cannot drop a live request lease");
                }
                Require(!File.Exists(Path.Combine(root, name)), "a resident host releases idle derivative handles");
                File.Copy(pdf, bmp, true);
                using (PreviewRequest.Stage(bmp, root, worker, cache: cache))
                    RequireNotice(ReadRequest(root), "failed", "invalid-image");
                CheckPdfText(pdf, root, worker);
                CheckPdfTextCleanup(pdf, root, worker);
            }
            WritePdf(pdf, 9001);
            using (PreviewRequest.Stage(pdf, root, worker)) RequireNotice(ReadRequest(root), "limit", "too-many-pixels");
            File.WriteAllText(pdf, "%PDF-1.7\ninvalid document", Encoding.ASCII);
            pdfBegan = false;
            using (PreviewRequest.Stage(pdf, root, worker, begin: _ => { CheckPlaceholder(root); pdfBegan = true; }))
            {
                Require(pdfBegan, "corrupt PDF published a prelaunch placeholder");
                RequireNotice(ReadRequest(root), "failed", "invalid-pdf");
            }
            using (var stream = File.OpenWrite(pdf)) stream.SetLength(MediaWorker.SourceByteLimit + 1L);
            using (PreviewRequest.Stage(pdf, root, worker, begin: _ => Require(false, "oversize PDF prelaunched")))
                RequireNotice(ReadRequest(root), "limit", "too-large");
            Require(EmptyStaging(root), "extended media leaves no staging files");
        }
        finally
        {
            foreach (var file in Directory.EnumerateFiles(media)) File.Delete(file);
            Directory.Delete(media);
        }
    }

    private static void CheckExif(string file, byte[] jpeg, string root, string worker)
    {
        foreach (bool little in new[] { true, false })
        foreach (int orientation in new[] { 0, 1, 6, 9 })
        {
            // 0 constructs an IFD0 without tag 274; 9 is not a valid orientation.
            var exif = new List<byte> { (byte)'E', (byte)'x', (byte)'i', (byte)'f', 0, 0 };
            Action<int, int> number = (value, size) => {
                for (int i = 0; i < size; i++)
                    exif.Add((byte)(value >> (8 * (little ? i : size - i - 1))));
            };
            exif.AddRange(little ? new byte[] { 0x49, 0x49 } : new byte[] { 0x4d, 0x4d });
            number(42, 2);
            number(8, 4);
            number(orientation == 0 ? 0 : 1, 2);
            if (orientation != 0)
            {
                number(274, 2); number(3, 2); number(1, 4);
                number(orientation, 2); number(0, 2);
            }
            number(0, 4);
            byte[] input = jpeg.Take(2).Concat(new byte[] { 0xff, 0xe1, 0, (byte)(exif.Count + 2) })
                .Concat(exif).Concat(jpeg.Skip(2)).ToArray();
            File.WriteAllBytes(file, input);
            bool began = false;
            using (PreviewRequest.Stage(file, root, worker, begin: _ => began = true))
            {
                var data = ReadRequest(root);
                Require(began == (orientation > 1), "only non-identity or invalid EXIF needs a worker");
                if (orientation <= 1)
                    Require(File.ReadAllBytes(Path.Combine(root, (string)data["image"])).SequenceEqual(input),
                        "IFD0 without Orientation or with Orientation=1 is staged byte-for-byte");
                else if (orientation == 6)
                    Require((int)data["width"] == 2 && (int)data["height"] == 3, "worker rotates EXIF 6");
            }
        }
    }

    private static void WritePdf(string file, int pageWidth)
    {
        WritePdfObjects(file, new[] {
            "<< /Type /Catalog /Pages 2 0 R >>",
            "<< /Type /Pages /Count 2 /Kids [3 0 R 4 0 R] >>",
            "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 " + pageWidth + " 2250] /Resources << /XObject << /Im1 5 0 R >> >> /Contents 6 0 R >>",
            "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 72 72] /Resources << >> >>",
            "<< /Type /XObject /Subtype /Image /Width 1 /Height 1 /ColorSpace /DeviceGray /BitsPerComponent 8 " +
                "/Filter /ASCIIHexDecode /Length 3 >>\nstream\n7F>\nendstream",
            PdfStream("q 16 0 0 16 10 10 cm /Im1 Do Q"),
        });
    }

    private static string PdfStream(string content)
    {
        return "<< /Length " + content.Length + " >>\nstream\n" + content + "\nendstream";
    }

    private static void WritePdfObjects(string file, string[] objects)
    {
        var pdf = new StringBuilder("%PDF-1.4\n");
        int entries = objects.Length + 1;
        var xref = new StringBuilder("xref\n0 " + entries + "\n0000000000 65535 f \n");
        for (int i = 0; i < objects.Length; i++)
        {
            xref.Append(pdf.Length.ToString("D10")).Append(" 00000 n \n");
            pdf.Append(i + 1).Append(" 0 obj\n").Append(objects[i]).Append("\nendobj\n");
        }
        int startXref = pdf.Length;
        pdf.Append(xref).Append("trailer\n<< /Size ").Append(entries).Append(" /Root 1 0 R >>\nstartxref\n")
            .Append(startXref).Append("\n%%EOF\n");
        File.WriteAllText(file, pdf.ToString(), Encoding.ASCII);
    }

    private static IEnumerable<string> RequestDirectories(string root)
    {
        return Directory.EnumerateDirectories(root).Where(dir => Path.GetFileName(dir) != PreviewRequest.LeaseDirectoryName);
    }

    private static bool EmptyStaging(string root)
    {
        var leases = Path.Combine(root, PreviewRequest.LeaseDirectoryName);
        return !Directory.EnumerateFiles(root).Any() && !RequestDirectories(root).Any() &&
            (!Directory.Exists(leases) || !Directory.EnumerateFileSystemEntries(leases).Any());
    }

    private static Dictionary<string, object> ReadRequest(string root)
    {
        return ReadRequestDirectory(RequestDirectories(root).Single());
    }

    private static Dictionary<string, object> ReadRequestDirectory(string directory)
    {
        string file = Path.Combine(directory, "request.previewreq");
        return new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(File.ReadAllText(file));
    }

    private static void RequireNotice(Dictionary<string, object> data, string kind, string code)
    {
        var notice = (Dictionary<string, object>)data["notice"];
        Require((string)notice["kind"] == kind && (string)notice["code"] == code &&
            data.ContainsKey("name") && data.ContainsKey("size") && data.ContainsKey("openable") && data.ContainsKey("zh") &&
            !data.ContainsKey("body") && !data.ContainsKey("image") && !data.ContainsKey("path") &&
            !data.ContainsKey("editable") && !data.ContainsKey("saveMode"), kind + " notice has only common fields and reason");
    }

    private static string CheckPlaceholder(string root)
    {
        string dir = RequestDirectories(root).Single();
        Require(File.Exists(Path.Combine(dir, "preparing")) &&
            new FileInfo(Path.Combine(dir, "request.previewreq")).Length == 0,
            "prelaunch sees only a placeholder");
        return dir;
    }

    private static void CheckTransientRequestCleanup(string file, string root)
    {
        using (var request = PreviewRequest.Stage(file, root))
        {
            string dir = Path.GetDirectoryName(request.RequestPath);
            string path = Path.Combine(dir, "ready");
            File.WriteAllText(path, "dismiss-v1");
            var reader = File.Open(path, FileMode.Open, FileAccess.Read, FileShare.Read);
            var release = new Thread(() => {
                try
                {
                    SpinWait.SpinUntil(() => !File.Exists(request.RequestPath), 3000);
                    Thread.Sleep(35); // Model an async marker read that outlives the first cleanup pass.
                }
                finally { reader.Dispose(); }
            });
            release.Start();
            try { request.Dispose(); }
            finally { release.Join(); }
            Require(!Directory.Exists(dir) && EmptyStaging(root),
                "closing a request retries transient sharing violations without leaving a lease or a ready marker");
        }
    }

    private static void CheckCancelled(string file, string root, string worker, bool loseFocus)
    {
        FileStream retain = null;
        PreviewRequest early = null;
        bool current = true, focused = true;
        try
        {
            Require(PreviewRequest.Stage(file, root, worker, current: () => current, publish: () => focused, begin: candidate => {
                early = candidate;
                string dir = CheckPlaceholder(root);
                // Hold the first file so we can inspect the state before cleanup completes.
                retain = File.Open(Path.Combine(dir, "request.previewreq"), FileMode.Open, FileAccess.Read, FileShare.Read);
                if (loseFocus) current = false;
                else focused = false;
            }) == null && early != null && early.Has("cancelled") &&
                new FileInfo(Path.Combine(RequestDirectories(root).Single(), "request.previewreq")).Length == 0,
                "abandonment writes cancelled before cleanup and publishes no payload");
        }
        finally
        {
            if (retain != null) retain.Dispose();
            if (early != null) early.Dispose();
        }
        Require(EmptyStaging(root), "cancelled staging is removed");
    }

    private static void CheckRecycle(string root, string file)
    {
        using (var request = PreviewRequest.Stage(file, root))
        using (var worker = Process.Start(new ProcessStartInfo(typeof(RequestTests).Assembly.Location, "--wait") {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardInput = true
        }))
        {
            string marker = Path.Combine(RequestDirectories(root).Single(), "recycle");
            File.WriteAllText(marker, "");
            using (var legacy = new RecycleWait(request.RecyclePid(), 0))
                Require(!legacy.Exited(159) && legacy.Exited(160), "empty recycle marker uses the legacy pause");
            File.WriteAllText(marker, "-1");
            Require(request.RecyclePid() == 0, "rejects a malformed recycle PID");
            File.WriteAllText(marker, worker.Id.ToString(System.Globalization.CultureInfo.InvariantCulture));
            Require(request.RecyclePid() == (uint)worker.Id, "reads the exiting runner's decimal PID");
            using (var waiting = new RecycleWait(request.RecyclePid(), 0))
            using (var newest = new AutoResetEvent(true))
            {
                Require(!waiting.Exited(160) && waiting.Remaining(1500) == 0 && !waiting.Exited(1500),
                    "a live PID does not signal exit at either deadline");
                Require(WaitHandle.WaitAny(new[] { waiting.ProcessExit, newest }, 0) == 1,
                    "a newer request can interrupt the recycle wait");
                worker.StandardInput.WriteLine();
                worker.StandardInput.Flush();
                Require(waiting.ProcessExit.WaitOne(1500) && waiting.Exited(200), "real process exit releases the handoff");
            }
        }
    }

    private static bool ReadOnly(string root)
    {
        var data = ReadRequest(root);
        return !data.ContainsKey("editable") && !data.ContainsKey("saveMode");
    }

    private static string Save(PreviewRequest request, int revision, string body)
    {
        var dir = Path.GetDirectoryName(request.RequestPath);
        var serializer = new JavaScriptSerializer();
        File.WriteAllText(Path.Combine(dir, "save.json"), serializer.Serialize(new { revision, body }));
        request.CheckSave();
        var response = serializer.Deserialize<Dictionary<string, object>>(File.ReadAllText(Path.Combine(dir, "save-result.json")));
        Require((int)response["revision"] == revision, "acknowledges the current revision");
        return (string)response["status"];
    }

    [System.Runtime.InteropServices.DllImport("kernel32.dll", CharSet = System.Runtime.InteropServices.CharSet.Unicode, SetLastError = true)]
    private static extern bool CreateHardLink(string link, string existing, IntPtr reserved);

    [System.Runtime.InteropServices.DllImport("kernel32.dll", CharSet = System.Runtime.InteropServices.CharSet.Unicode, SetLastError = true)]
    [return: System.Runtime.InteropServices.MarshalAs(System.Runtime.InteropServices.UnmanagedType.U1)]
    private static extern bool CreateSymbolicLink(string link, string existing, int flags);

    private static void CheckCli(string fixtures, string original, string worker)
    {
        var options = PreviewCli.Parse(new[] { "--read-only", "--path", original, "--wait", "--lang", "zh" });
        Require(options.ReadOnly && options.Wait && options.Target == original && options.Language == "zh", "CLI options");
        Require(PreviewCli.Parse(new[] { "--close" }).Command == "close" &&
            PreviewCli.Parse(new[] { "-v" }).Command == "version" && PreviewCli.Parse(new[] { "-h" }).Command == "help", "CLI actions");
        Require(PreviewCli.Parse(new[] { "--", "-file.txt" }).Target == "-file.txt", "CLI literal path");
        foreach (string[] args in new[] { new[] { "--not-a-flag" }, new[] { "--lang", "ja", original },
            new[] { "--lang" }, new[] { "--read-only" }, new[] { "--close", original },
            new[] { original, original }, new[] { original, "--wait", "--wait" } })
            Reject(() => PreviewCli.Parse(args), "invalid CLI arguments");
        string current = Directory.GetCurrentDirectory();
        try
        {
            Directory.SetCurrentDirectory(fixtures);
            Require(PreviewCli.LocalPath(@".\Markdown.md") == original && PreviewCli.LocalPath(original) == original &&
                PreviewCli.LocalPath(@".\") == fixtures && PreviewCli.LocalPath(Path.GetPathRoot(fixtures)) == Path.GetPathRoot(fixtures),
                "relative and absolute CLI file and folder paths");
        }
        finally { Directory.SetCurrentDirectory(current); }
        foreach (string path in new[] { original + ":stream", @"\\server\share\file.txt", @"\\.\CON", "C:relative.txt",
            Path.Combine(fixtures, "missing.txt") })
            Reject(() => PreviewCli.LocalPath(path), "invalid CLI target");

        string roaming = Path.Combine(fixtures, "appdata");
        string cli = PreviewRequest.EnsureRoot(cli: true, roaming: roaming);
        string windows = PreviewRequest.EnsureRoot(roaming: roaming);
        string requests = Path.Combine(roaming, "dev.flashpeek.windows", "requests");
        Require(cli == Path.Combine(requests, "cli", "v2", "sessions") && windows == Path.Combine(requests, "windows", "v2", "sessions"),
            "CLI and Explorer have separate versioned staging roots");
        string before = File.ReadAllText(original);
        using (var request = PreviewRequest.Stage(original, cli, readOnly: true, language: options.Language, strictAccess: true))
        {
            Require(ReadOnly(cli) && (bool)ReadRequest(cli)["zh"] && EmptyStaging(windows), "CLI read-only Chinese request");
            string requestFolder = Path.GetDirectoryName(request.RequestPath);
            string save = Path.Combine(requestFolder, "save.json");
            File.WriteAllText(save, "{\"revision\":1,\"body\":\"must not write\"}");
            request.CheckSave();
            Require(File.ReadAllText(original) == before && !File.Exists(Path.Combine(requestFolder, "save-result.json")), "CLI read-only broker refuses writes");
        }
        using (PreviewRequest.Stage(original, cli, language: "en", strictAccess: true))
            Require(!(bool)ReadRequest(cli)["zh"] && !ReadOnly(cli), "CLI English retains shell edit rules");
        using (File.Open(original, FileMode.Open, FileAccess.ReadWrite, FileShare.None))
        {
            Reject(() => PreviewRequest.Stage(original, cli, strictAccess: true), "CLI inaccessible target");
            Require(PreviewCli.LocalPath(original) == original, "CLI path validation does not open the file");
            using (PreviewRequest.Stage(original, cli, cliActions: true))
                RequireNotice(ReadRequest(cli), "failed", "file-unavailable");
        }

        var stale = DateTime.UtcNow.AddDays(-2);
        Func<string, bool, string> pdfRequest = (parent, expired) => {
            string dir = Directory.CreateDirectory(Path.Combine(parent, Guid.NewGuid().ToString("D"))).FullName;
            foreach (string marker in new[] { "request.previewreq", "pdf-text.json", "pdf-text.tmp",
                "pdf-text-result.json", "pdf-text-result.tmp", "pdf-text-data.tmp" })
                File.WriteAllText(Path.Combine(dir, marker), "");
            if (expired) Directory.SetLastWriteTimeUtc(dir, stale);
            return dir;
        };
        string expiredCli = pdfRequest(cli, true), recentCli = pdfRequest(cli, false);
        string expiredShell = pdfRequest(windows, true), expiredExternal = pdfRequest(requests, true);
        string legacyRoot = Path.Combine(requests, "cli"), legacyCli = pdfRequest(legacyRoot, false);
        string legacyV2 = pdfRequest(Path.Combine(legacyRoot, "v2"), true);
        string legacySave = Path.Combine(legacyCli, "save.json"), legacyImage = Path.Combine(legacyRoot, "image-" + new string('b', 64) + ".png");
        File.WriteAllText(legacySave, "Legacy draft");
        File.WriteAllText(legacyImage, "");
        Directory.SetLastWriteTimeUtc(legacyCli, stale);
        File.SetLastWriteTimeUtc(legacyImage, stale);
        string staleImage = Path.Combine(cli, "image-" + new string('a', 64) + ".png"), unknown = Path.Combine(cli, "unrelated.tmp");
        foreach (string file in new[] { staleImage, unknown })
        {
            File.WriteAllText(file, "");
            File.SetLastWriteTimeUtc(file, stale);
        }
        string editable = Path.Combine(fixtures, "idle-cli.md"), activeCli;
        File.WriteAllText(editable, "Original");
        using (var request = PreviewRequest.Stage(editable, cli, strictAccess: true))
        {
            activeCli = Path.GetDirectoryName(request.RequestPath);
            Directory.SetLastWriteTimeUtc(activeCli, stale);
            PruneCliInChild(roaming);
            Require(Directory.Exists(activeCli) && File.Exists(request.RequestPath) &&
                Directory.GetLastWriteTimeUtc(activeCli) < DateTime.UtcNow.AddDays(-1), "CLI pruning leaves the expired active request untouched");
            Require(Save(request, 1, "Saved after pruning") == "saved" && File.ReadAllText(editable) == "Saved after pruning",
                "the idle editor can still save after a new CLI starts");
        }
        Require(!Directory.Exists(activeCli), "closing an old request also releases and removes its lease");
        Require(!Directory.Exists(expiredCli) && !File.Exists(staleImage), "CLI prunes expired staging and PDF text artifacts");
        Require(Directory.Exists(recentCli) && File.Exists(unknown) && Directory.Exists(expiredShell) &&
            Directory.Exists(expiredExternal), "CLI pruning preserves recent, unrelated and other namespaces' files");
        Require(File.ReadAllText(legacySave) == "Legacy draft" && File.Exists(legacyImage) && Directory.Exists(legacyV2),
            "CLI pruning cannot touch either legacy staging format or its rasters");
        CheckCrashedPdf(fixtures, roaming, cli, worker, stale);

        string leaseRoot = Path.Combine(cli, PreviewRequest.LeaseDirectoryName);
        string redirected = Directory.CreateDirectory(Path.Combine(fixtures, "redirected-leases")).FullName;
        Directory.Delete(leaseRoot); // All scoped leases have been released.
        CreateJunction(leaseRoot, redirected);
        try
        {
            Reject(() => PreviewRequest.Stage(original, cli), "host rejects a junction used as the lock directory");
            Reject(() => PreviewRequest.Prune(cli: true, roaming: roaming), "pruning rejects a junction used as the lock directory");
            Require(!Directory.EnumerateFileSystemEntries(redirected).Any(), "no leases written through a junction");
        }
        finally { Directory.Delete(leaseRoot); Directory.Delete(redirected); }
    }

    private static void PruneCliInChild(string roaming)
    {
        using (var pruner = Process.Start(new ProcessStartInfo(typeof(RequestTests).Assembly.Location,
            "--prune-cli \"" + roaming + "\"") { UseShellExecute = false, CreateNoWindow = true }))
            Require(pruner.WaitForExit(5000) && pruner.ExitCode == 0, "separate CLI process finishes pruning");
    }

    private static void HoldPdf(string roaming, string pdf, string worker)
    {
        using (var cache = new PreviewImages())
        using (var request = PreviewRequest.Stage(pdf, PreviewRequest.EnsureRoot(cli: true, roaming: roaming), worker, cache: cache))
        {
            var directory = Path.GetDirectoryName(request.RequestPath);
            File.WriteAllText(Path.Combine(directory, "ready"), "");
            Console.WriteLine(Path.GetFileName(directory));
            while (Console.ReadLine() != null)
            {
                request.CheckPdfPage();
                Console.WriteLine("checked");
            }
        }
    }

    private static string ReadChildLine(Process child)
    {
        var line = child.StandardOutput.ReadLineAsync();
        Require(line.Wait(5000) && line.Result != null, "PDF lease holder acknowledges the request");
        return line.Result;
    }

    private static void CheckCrashedPdf(string fixtures, string roaming, string cli, string worker, DateTime stale)
    {
        string pdf = Path.Combine(fixtures, "idle-cli.pdf");
        WritePdf(pdf, 96);
        string directory, first, second;
        using (var holder = Process.Start(new ProcessStartInfo(typeof(RequestTests).Assembly.Location,
            "--hold-pdf \"" + roaming + "\" \"" + pdf + "\" \"" + worker + "\"")
            { UseShellExecute = false, CreateNoWindow = true, RedirectStandardInput = true, RedirectStandardOutput = true }))
        {
            try
            {
                directory = Path.Combine(cli, ReadChildLine(holder));
                first = Path.Combine(cli, (string)ReadRequestDirectory(directory)["image"]);
                var serializer = new JavaScriptSerializer();
                Func<int, int, string> pageImage = (revision, page) => {
                    File.WriteAllText(Path.Combine(directory, "pdf-page.json"), serializer.Serialize(new { revision, page }));
                    holder.StandardInput.WriteLine("page");
                    Require(ReadChildLine(holder) == "checked", "PDF holder processes the next page command");
                    var reply = serializer.Deserialize<Dictionary<string, object>>(File.ReadAllText(Path.Combine(directory, "pdf-page-result.json")));
                    Require((string)reply["status"] == "ok" && (int)reply["revision"] == revision, "PDF paging still succeeds");
                    return Path.Combine(cli, (string)reply["image"]);
                };
                second = pageImage(1, 2);
                Require(first != second, "PDF pages have distinct rasters");
                File.SetLastWriteTimeUtc(first, stale);
                File.SetLastWriteTimeUtc(second, stale);
                Directory.SetLastWriteTimeUtc(directory, stale);
                PruneCliInChild(roaming);
                Require(File.Exists(first) && File.Exists(second), "pruning does not delete either live PDF raster");
                Require(pageImage(2, 1) == first, "the PDF host can return to the same cached raster after pruning");
                File.WriteAllText(Path.Combine(directory, "pdf-text-result.tmp"), "");
                Directory.SetLastWriteTimeUtc(directory, stale);
                var stamp = Directory.GetLastWriteTimeUtc(directory);
                var lease = Path.Combine(cli, PreviewRequest.LeaseDirectoryName, Path.GetFileName(directory) + ".lease");
                Require(File.Exists(lease) && !File.Exists(Path.Combine(directory, "request.lease")), "lock is outside the live request directory");
                holder.Kill();
                Require(holder.WaitForExit(5000), "Windows releases all lease handles when the host is killed");
                Require(!File.Exists(lease) && Directory.GetLastWriteTimeUtc(directory) == stamp,
                    "delete-on-close leaves the abandoned request's timestamp unchanged");
            }
            finally { if (!holder.HasExited) { holder.Kill(); holder.WaitForExit(5000); } }
        }
        PruneCliInChild(roaming);
        Require(!Directory.Exists(directory) && !File.Exists(first) && !File.Exists(second),
            "the next prune reclaims the killed host's stale request and both unused rasters");
    }

    private static void Reject(Action action, string label)
    {
        try { action(); }
        catch (ArgumentException) { return; }
        catch (IOException) { return; }
        Require(false, label);
    }

    private static void Require(bool result, string description)
    {
        if (!result) throw new Exception(description);
    }
}
