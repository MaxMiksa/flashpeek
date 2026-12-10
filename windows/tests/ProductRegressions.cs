using System;
using System.Collections;
using System.Collections.Generic;
using System.Diagnostics;
using System.IO;
using System.IO.Compression;
using System.Linq;
using System.Runtime.InteropServices;
using System.Security.AccessControl;
using System.Security.Principal;
using System.Text;
using System.Threading;
using System.Web.Script.Serialization;

internal static partial class RequestTests
{
    private const string DerivativeRestartProbe = "FLASHPEEK_TEST_DERIVATIVE_RESTART";

    private sealed class IsolatedDerivativeCache : PreviewImages
    {
        private readonly string root;
        internal IsolatedDerivativeCache(string root, bool keepDerivatives = false) : base(keepDerivatives)
        { this.root = root; }
        protected override string DiskRoot() { return root; }
        protected override int DiskEntryLimit { get { return 2; } }
    }

    private static void CheckProductRegressions(string workspace, string worker)
    {
        if (Environment.GetEnvironmentVariable(DerivativeRestartProbe) == "1")
        {
            using (var cache = new IsolatedDerivativeCache(Path.Combine(workspace, "private-derivatives")))
            using (var request = PreviewRequest.Stage(Path.Combine(workspace, "disk-derivative.png"),
                Path.Combine(workspace, "requests"), worker, cache: cache))
                Require(request != null && request.HasImage, "fresh process hits disk without its worker");
            return;
        }
        string fixture = Directory.CreateDirectory(Path.Combine(workspace, "product-" + Guid.NewGuid().ToString("N"))).FullName;
        string root = Path.Combine(fixture, "requests");
        try
        {
            CheckPrimeWindowClaim();
            // Start before other media cases can occupy the background writer.
            CheckDerivativeDisk(fixture, root, worker);
            CheckTextAndActions(fixture, root);
            CheckGraphviz(fixture);
            CheckSaveMailbox(fixture, root);
            CheckTopLevel(fixture, root);
            CheckCliPipeNames();
            CheckSessionReplacement(fixture, root, worker);
            CheckBackgroundReplacement(fixture, root, worker);
            CheckWideDirectoryNavigation(fixture, root, worker);
            CheckSourceChanges(fixture, root, worker);
            CheckLinkedReload(fixture, root, worker);
            CheckLinkedIdentityReplacement(fixture, root, worker);
            CheckLinkedMarkdownChild(fixture, root);
            CheckExplorerSelection(fixture, root, worker);
            CheckLinkedNavigation(fixture, root, worker);
            CheckArchiveEntries(fixture, root, worker);
            CheckLargeArchivePaging(fixture, root);
            CheckCurrentPdfPage(fixture, root, worker);
            CheckTextChunks(fixture, root);
            CheckDirectRasterReuse(fixture, root);
            CheckRawAndFont(fixture, root, worker);
            CheckOfficeVisualsAndArchive(fixture, root, worker);
            CheckWindowRouting(fixture, root, worker);
            Require(EmptyStaging(root), "all product regression requests cleaned up");
            Console.WriteLine("Backend product regressions passed.");
        }
        finally { Directory.Delete(fixture, true); }
    }

    [DllImport("user32.dll", CharSet = CharSet.Unicode, EntryPoint = "CreateWindowExW", SetLastError = true)]
    private static extern IntPtr PrimeTestCreateWindow(uint ex, string cls, string title, uint style,
        int x, int y, int width, int height, IntPtr parent, IntPtr menu, IntPtr instance, IntPtr parameter);
    [DllImport("user32.dll", EntryPoint = "DestroyWindow")] private static extern bool PrimeTestDestroyWindow(IntPtr hwnd);
    [DllImport("user32.dll", CharSet = CharSet.Unicode, EntryPoint = "SetPropW")] private static extern bool PrimeTestSetProp(IntPtr hwnd, string name, IntPtr value);
    [DllImport("user32.dll", CharSet = CharSet.Unicode, EntryPoint = "GetPropW")] private static extern IntPtr PrimeTestGetProp(IntPtr hwnd, string name);
    [DllImport("user32.dll", EntryPoint = "GetWindowLongPtrW", SetLastError = true)] private static extern IntPtr PrimeTestGetStyle(IntPtr hwnd, int index);

    private static void CheckPrimeWindowClaim()
    {
        Require(PrimeWindow.DecodeStyle(PrimeWindow.EncodeStyle(0)) == 0 &&
            PrimeWindow.DecodeStyle(PrimeWindow.EncodeStyle(uint.MaxValue)) == uint.MaxValue, "prime style encoding");
        var window = PrimeTestCreateWindow(0, "STATIC", "", 0, 0, 0, 0, 0, new IntPtr(-3), IntPtr.Zero, IntPtr.Zero, IntPtr.Zero);
        Require(window != IntPtr.Zero, "prime test message window");
        try
        {
            var pid = (uint)Process.GetCurrentProcess().Id;
            var original = unchecked((uint)PrimeTestGetStyle(window, -20).ToInt64());
            Require(!PrimeWindow.Claim(window, pid == uint.MaxValue ? pid - 1 : pid + 1) &&
                PrimeTestGetProp(window, PrimeWindow.Claimed) == IntPtr.Zero, "prime rejects another process");
            Require(PrimeTestSetProp(window, PrimeWindow.Style, new IntPtr(0x100000001L)) &&
                !PrimeWindow.Claim(window, pid) && PrimeTestGetProp(window, PrimeWindow.Style) != IntPtr.Zero,
                "prime preserves invalid backup on failure");
            Require(PrimeTestSetProp(window, PrimeWindow.Style, PrimeWindow.EncodeStyle(original)) &&
                PrimeTestSetProp(window, PrimeWindow.Owner, new IntPtr(pid)), "prime test properties");
            Require(!PrimeWindow.Claim(window, 0) && PrimeWindow.Claim(window, pid) &&
                PrimeTestGetProp(window, PrimeWindow.Claimed) == new IntPtr(1) &&
                PrimeTestGetProp(window, PrimeWindow.Style) == IntPtr.Zero &&
                PrimeTestGetProp(window, PrimeWindow.Owner) == IntPtr.Zero &&
                unchecked((uint)PrimeTestGetStyle(window, -20).ToInt64()) == original, "prime claim restores style");
            var name = "Local\\FlashPeek.PrimeWindow." + pid.ToString(System.Globalization.CultureInfo.InvariantCulture);
            using (var keeper = new Mutex(false, name))
            {
                var thread = new Thread(() => { var orphan = new Mutex(false, name); orphan.WaitOne(); });
                thread.Start();
                Require(thread.Join(3000), "prime owner thread exits");
                Require(PrimeWindow.Claim(window, pid), "prime claim accepts abandoned mutex");
            }
        }
        finally { PrimeTestDestroyWindow(window); }
    }

    private static void CheckDirectRasterReuse(string fixture, string root)
    {
        string source = Path.Combine(fixture, "direct-cache.png");
        string store = Path.Combine(fixture, "direct-cache-private");
        using (var bitmap = new System.Drawing.Bitmap(256, 256))
        {
            var random = new Random(17);
            for (int y = 0; y < bitmap.Height; y++)
                for (int x = 0; x < bitmap.Width; x++)
                    bitmap.SetPixel(x, y, System.Drawing.Color.FromArgb(random.Next() | unchecked((int)0xff000000)));
            bitmap.Save(source, System.Drawing.Imaging.ImageFormat.Png);
        }
        var bytes = File.ReadAllBytes(source);
        Require(bytes.Length > 65536, "fixture exercises streamed direct staging");
        using (var cache = new IsolatedDerivativeCache(store, keepDerivatives: true))
        {
            string asset;
            using (var cold = PreviewRequest.Stage(source, root, cache: cache))
                asset = (string)ReadRequest(root)["image"];
            Require(File.ReadAllBytes(Path.Combine(root, asset)).SequenceEqual(bytes),
                "streamed direct PNG retains exactly the authenticated source bytes after closing");
            Require(!Directory.Exists(store), "direct small PNG never enters the persistent cache");
            using (var hot = PreviewRequest.Stage(source, root, cache: cache, cliActions: true))
                Require((string)ReadRequest(root)["image"] == asset, "direct small PNG is reused through the CLI lane");
            var timestamp = File.GetLastWriteTimeUtc(source);
            bytes[0] ^= 1; // Break the magic without altering length.
            File.WriteAllBytes(source, bytes);
            File.SetLastWriteTimeUtc(source, timestamp);
            using (var changed = PreviewRequest.Stage(source, root, cache: cache))
                Require(!ReadRequest(root).ContainsKey("image"), "same-length rewrite with restored timestamp cannot hit the old image");
            File.Delete(source);
        }
    }

    private static void CheckDerivativeDisk(string fixture, string root, string worker)
    {
        string probe = Directory.CreateDirectory(Path.Combine(fixture, "derivative-restart")).FullName;
        string source = Path.Combine(probe, "disk-derivative.png");
        string store = Path.Combine(probe, "private-derivatives");
        string noDecoder = Path.Combine(probe, "no-decoder.exe");
        string staging = Directory.CreateDirectory(Path.Combine(root, "disk-test")).FullName;
        Func<string, string, PreviewImages.DiskKey> identify = (path, recipe) => {
            using (var input = PreviewLinkedFile.OpenLocal(path, FileAccess.Read, FileShare.Read))
            {
                PreviewEdit.Version version;
                Require(PreviewEdit.IsLocalHandle(input, path, out version), "cache fixture is an ordinary local handle");
                return PreviewImages.Identify(input, version, PreviewImages.ChangeTime(input), path, "png", recipe);
            }
        };
        Func<PreviewImages, PreviewImages.DiskKey, bool> hit = (cache, key) => {
            PreviewImages.Lease copied;
            var data = new Dictionary<string, object>();
            bool found = cache.TryDisk(root, staging, key, data, () => true, out copied);
            if (copied != null)
            {
                using (copied)
                    Require(File.Exists(Path.Combine(root, copied.Name)) && data.ContainsKey("imageWidth"),
                        "hit copies a verified raster into the request root");
            }
            return found;
        };
        const string recipeName = "png/wic/bounded-2048-3mp/worker-auto";
        using (var bmp = new System.Drawing.Bitmap(2200, 1024))
            bmp.Save(source, System.Drawing.Imaging.ImageFormat.Png);
        string disabled = Environment.GetEnvironmentVariable("FLASHPEEK_DISABLE_DERIVATIVE_CACHE");
        Environment.SetEnvironmentVariable("FLASHPEEK_DISABLE_DERIVATIVE_CACHE", null);
        string phase = "source identity";
        string original = null;
        try
        {
            var key = identify(source, recipeName);
            Require(key != null, "disk cache fixture has stable NTFS/ReFS identity");
            using (var cache = new IsolatedDerivativeCache(store))
            {
                phase = "publish";
                using (var request = PreviewRequest.Stage(source, root, worker, cache: cache))
                    Require(request != null && request.HasImage, "cold PNG publishes a worker derivative");
                phase = "entry commit";
                // Observe the commit without taking the gate before the writer.
                Require(SpinWait.SpinUntil(() => {
                    if (!Directory.Exists(store)) return false;
                    original = Directory.GetFiles(store, "*.entry").SingleOrDefault();
                    return original != null;
                }, 5000), "published derivative entry is committed");
                phase = "private file owners and DACLs";
                using (var identity = WindowsIdentity.GetCurrent())
                {
                    RequireDerivativeAcl("root", Directory.GetAccessControl(store), identity.User);
                    foreach (var file in new[] { Path.Combine(store, "gate"), Path.Combine(store, "key"), original })
                        RequireDerivativeAcl(file == original ? "entry" : Path.GetFileName(file),
                            File.GetAccessControl(file), identity.User);
                }
                phase = "authenticated read";
                Require(SpinWait.SpinUntil(() => hit(cache, key), 5000), "committed derivative is readable after request disposal");
                phase = "decoderless child";
                var start = new ProcessStartInfo(typeof(RequestTests).Assembly.Location,
                    "--product-regressions \"" + probe + "\" \"" + noDecoder + "\"") {
                    UseShellExecute = false, CreateNoWindow = true
                };
                start.EnvironmentVariables[DerivativeRestartProbe] = "1";
                using (var child = Process.Start(start))
                {
                    bool exited = child.WaitForExit(5000);
                    if (!exited && !child.HasExited)
                    {
                        try { child.Kill(); }
                        catch (InvalidOperationException) { }
                        child.WaitForExit(1000);
                    }
                    Require(exited && child.ExitCode == 0, "fresh process hits disk without its worker");
                }

                phase = "integrity, eviction and invalidation";
                var other = identify(source, "other");
                var third = identify(source, "third");
                using (var request = PreviewRequest.Stage(source, root, noDecoder, cache: cache))
                {
                    Require(request != null && request.HasImage, "committed derivative publishes from disk");
                    var data = ReadSessionFile(request, "request.previewreq");
                    cache.ClearIdleCache();
                    foreach (string file in Directory.EnumerateFiles(store))
                        using (File.Open(file, FileMode.Open, FileAccess.Read, FileShare.None)) { }
                    var looseAcl = Directory.GetAccessControl(store);
                    var extraRule = new FileSystemAccessRule(
                        new SecurityIdentifier(WellKnownSidType.WorldSid, null), FileSystemRights.ReadAndExecute,
                        AccessControlType.Allow);
                    looseAcl.AddAccessRule(extraRule);
                    try
                    {
                        Directory.SetAccessControl(store, looseAcl);
                        Require(!hit(cache, key), "a warmed cache rejects a loosened directory ACL");
                    }
                    finally
                    {
                        looseAcl.RemoveAccessRuleSpecific(extraRule);
                        Directory.SetAccessControl(store, looseAcl);
                    }
                    Require(hit(cache, key), "restoring the private ACL restores safe hits");
                    byte[] tampered = File.ReadAllBytes(original);
                    tampered[tampered.Length / 2] ^= 1;
                    File.WriteAllBytes(original, tampered);
                    Require(!hit(cache, key), "tampered payload fails authentication");

                    string stagedName = (string)data["image"];
                    string copy = Path.Combine(staging, "rerender.png");
                    File.Copy(Path.Combine(root, stagedName), copy);
                    using (var asset = cache.Stage(root, "png", null, copy))
                    {
                        cache.StoreDisk(root, key, asset, data);
                        cache.StoreDisk(root, other, asset, data);
                        Thread.Sleep(30);
                        Require(hit(cache, key), "reading the oldest entry renews its recency");
                        cache.StoreDisk(root, third, asset, data);
                        Require(Directory.GetFiles(store, "*.entry").Length == 2 && hit(cache, key) &&
                            hit(cache, third) && !hit(cache, other), "LRU evicts the untouched oldest entry");
                        Environment.SetEnvironmentVariable("FLASHPEEK_DISABLE_DERIVATIVE_CACHE", "1");
                        Require(!hit(cache, key) && identify(source, recipeName) == null, "kill switch bypasses disk");
                        cache.StoreDisk(root, other, asset, data);
                        Environment.SetEnvironmentVariable("FLASHPEEK_DISABLE_DERIVATIVE_CACHE", null);
                        Require(!hit(cache, other), "kill switch also prevents writes");
                        File.WriteAllText(Path.Combine(store, "key"), "corrupt");
                        Require(!hit(cache, key), "corrupt secret safely misses");
                        cache.StoreDisk(root, key, asset, data);
                        Require(hit(cache, key) && !hit(cache, third), "secret replacement drops the old generation");
                        var stamp = File.GetLastWriteTimeUtc(source);
                        string renamed = Path.Combine(fixture, "renamed.png");
                        File.Move(source, renamed);
                        Require(!hit(cache, identify(renamed, recipeName)), "rename misses");
                        File.Copy(renamed, source);
                        File.SetLastWriteTimeUtc(source, stamp);
                        var replaced = identify(source, recipeName);
                        Require(!hit(cache, replaced), "same-path replacement misses");
                        cache.StoreDisk(root, replaced, asset, data);
                        Require(hit(cache, replaced), "replacement has its own cache identity");
                        byte[] changed = File.ReadAllBytes(source);
                        changed[changed.Length / 2] ^= 1;
                        File.WriteAllBytes(source, changed);
                        File.SetLastWriteTimeUtc(source, stamp);
                        Require(!hit(cache, identify(source, recipeName)), "same-size, same-mtime rewrite misses");
                        Require(cache.ClearDiskCache() && !hit(cache, replaced), "explicit cleanup clears entries and secret");
                    }
                }
            }
        }
        catch
        {
            ReportDerivativeFailure(phase, store, original);
            throw;
        }
        finally
        {
            Environment.SetEnvironmentVariable("FLASHPEEK_DISABLE_DERIVATIVE_CACHE", disabled);
            Directory.Delete(staging);
        }
    }

    private static void RequireDerivativeAcl(string kind, FileSystemSecurity acl, SecurityIdentifier user)
    {
        Require(user.Equals(acl.GetOwner(typeof(SecurityIdentifier))), kind + " owner is the current user");
        var allowed = acl.GetAccessRules(true, true, typeof(SecurityIdentifier)).OfType<FileSystemAccessRule>()
            .Where(rule => rule.AccessControlType == AccessControlType.Allow).ToArray();
        Require(acl.AreAccessRulesProtected && allowed.Length == 1 && user.Equals(allowed[0].IdentityReference),
            kind + " DACL is protected and allows only the current user");
    }

    [DllImport("advapi32.dll", SetLastError = true)]
    private static extern bool GetTokenInformation(IntPtr token, int information, IntPtr buffer, int length, out int needed);

    private static string DerivativeTokenOwner(WindowsIdentity identity)
    {
        const int TokenOwner = 4;
        int bytes;
        GetTokenInformation(identity.Token, TokenOwner, IntPtr.Zero, 0, out bytes);
        if (bytes <= 0) return "unavailable";
        var buffer = Marshal.AllocHGlobal(bytes);
        try
        {
            return GetTokenInformation(identity.Token, TokenOwner, buffer, bytes, out bytes)
                ? new SecurityIdentifier(Marshal.ReadIntPtr(buffer)).Value : "unavailable";
        }
        finally { Marshal.FreeHGlobal(buffer); }
    }

    private static string DerivativeObjectOwner(string path, bool directory = false)
    {
        if (path == null) return "not observed";
        try
        {
            FileSystemSecurity acl = directory ? (FileSystemSecurity)Directory.GetAccessControl(path, AccessControlSections.Owner)
                : File.GetAccessControl(path, AccessControlSections.Owner);
            var owner = acl.GetOwner(typeof(SecurityIdentifier));
            return owner == null ? "unavailable" : owner.Value;
        }
        catch (IOException) { return "unavailable"; }
        catch (UnauthorizedAccessException) { return "unavailable"; }
        catch (System.Security.SecurityException) { return "unavailable"; }
    }

    private static void ReportDerivativeFailure(string phase, string store, string entry)
    {
        using (var identity = WindowsIdentity.GetCurrent())
            Console.Error.WriteLine("Derivative cache phase={0}; user={1}; token owner={2}; root owner={3}; gate owner={4}; key owner={5}; entry owner={6}",
                phase, identity.User.Value, DerivativeTokenOwner(identity), DerivativeObjectOwner(store, directory: true),
                DerivativeObjectOwner(Path.Combine(store, "gate")), DerivativeObjectOwner(Path.Combine(store, "key")), DerivativeObjectOwner(entry));
    }

    private static void CheckGraphviz(string workspace)
    {
        string fixture = Directory.CreateDirectory(Path.Combine(workspace, "graphviz-" + Guid.NewGuid().ToString("N"))).FullName;
        string dot = Path.Combine(fixture, "01.DOT"), gv = Path.Combine(fixture, "02.Gv");
        string root = Path.Combine(fixture, "requests");
        const int limit = 64 * 1024;
        const string body = "digraph {\r\n  a -> \"中文😀\" [URL=\"https://example.invalid\"];\r\n}\r\n";
        var utf8 = new UTF8Encoding(false);
        var utf16 = new UnicodeEncoding(false, true);
        try
        {
            File.WriteAllText(dot, body, utf8);
            File.WriteAllText(gv, body, utf8);
            Require(PreviewRequest.Neighbors(dot, filesOnly: true).next == gv &&
                PreviewRequest.Neighbors(gv, filesOnly: true).previous == dot, "DOT and GV are navigable neighbors");
            for (int entry = 0; entry < 3; entry++)
            {
                bool cli = entry != 0;
                foreach (string path in new[] { dot, gv })
                {
                    using (var request = PreviewRequest.Stage(path, root, strictAccess: cli, cliActions: cli,
                        readOnly: entry == 2, sessionParts: true))
                    {
                        RequireGraphviz(request, path, body, "utf-8", false);
                        WriteSessionFile(request, "ready", "");
                        WriteSessionFile(request, "save.json", "{\"revision\":1,\"body\":\"forged draft\"}");
                        request.CheckSave();
                        Require(!request.Has("save-result.json") && File.ReadAllText(path) == body,
                            "Graphviz never accepts a save command from Explorer or CLI");
                    }
                }
            }

            foreach (var source in new[] {
                new { encoding = (Encoding)new UTF8Encoding(true), name = "utf-8" },
                new { encoding = (Encoding)utf16, name = "utf-16le" },
                new { encoding = (Encoding)new UnicodeEncoding(true, false), name = "utf-16be" },
                new { encoding = (Encoding)new UTF32Encoding(false, true), name = "utf-32le" },
                new { encoding = (Encoding)new UTF32Encoding(true, true), name = "utf-32be" }
            })
            {
                File.WriteAllText(dot, body, source.encoding);
                using (var request = PreviewRequest.Stage(dot, root))
                    RequireGraphviz(request, dot, body, source.name, false);
            }

            string exact = "graph {}" + new string(' ', limit - "graph {}".Length);
            File.WriteAllText(dot, exact, utf8);
            using (var request = PreviewRequest.Stage(dot, root))
                RequireGraphviz(request, dot, exact, "utf-8", false);

            string head = exact.Substring(0, limit - 1);
            File.WriteAllBytes(dot, utf8.GetBytes(head + "😀").Concat(new byte[] { 0xFF }).ToArray());
            using (var tail = new FileStream(dot, FileMode.Open, FileAccess.Read, FileShare.Read))
            {
                // Lock all bytes after the first 64 KiB to catch even one byte of lookahead.
                tail.Lock(limit, tail.Length - limit);
                using (var request = PreviewRequest.Stage(dot, root, strictAccess: true, cliActions: true))
                {
                    RequireGraphviz(request, dot, head, "utf-8", true);
                    WriteSessionFile(request, "ready", "");
                    WriteSessionFile(request, "text-chunk.json", "{\"revision\":1,\"action\":\"tail\"}");
                    request.CheckTextChunk(() => true);
                    Require(!request.Has("text-chunk-result.json"), "Graphviz excerpt never grants text paging");
                }
            }

            string wide = new string(' ', limit / 2 - 2);
            File.WriteAllText(dot, wide + "😀", utf16); // Last sampled code unit is a high surrogate.
            using (var request = PreviewRequest.Stage(dot, root))
                RequireGraphviz(request, dot, wide, "utf-16le", true);
            string cjk = new string('中', limit / 3 - 1);
            File.WriteAllText(dot, cjk + "😀😀", utf16); // Raw UTF-16 is small enough, decoded UTF-8 isn't.
            using (var request = PreviewRequest.Stage(dot, root))
                RequireGraphviz(request, dot, cjk + "😀", "utf-16le", true);

            foreach (var invalid in new[] { new byte[] { 0xD0, 0xCF, 0x11, 0xE0 }, new byte[] { 0xF0, 0x9F, 0x98 },
                new byte[] { 0xFF, 0xFE, 0x3D, 0xD8 }, new byte[] { 0x61, 0, 0x62 } })
            {
                File.WriteAllBytes(dot, invalid);
                using (var request = PreviewRequest.Stage(dot, root, strictAccess: true, cliActions: true))
                    RequireNotice(ReadSessionFile(request, "request.previewreq"), "failed", "invalid-text");
            }
            Console.WriteLine("Graphviz backend regressions passed.");
        }
        finally { Directory.Delete(fixture, true); }
    }

    private static void RequireGraphviz(PreviewRequest request, string path, string body, string encoding, bool truncated)
    {
        var data = ReadSessionFile(request, "request.previewreq");
        Require(Object.Equals(data["name"], Path.GetFileName(path)) &&
            Object.Equals(data["ext"], Path.GetExtension(path).Substring(1).ToLowerInvariant()) &&
            Convert.ToInt64(data["size"]) == new FileInfo(path).Length && Object.Equals(data["truncated"], truncated) &&
            Object.Equals(data["encoding"], encoding) && Object.Equals(data["body"], body),
            "Graphviz publishes bounded, decoded source in standard body fields");
        Require(!data.ContainsKey("editable") && !data.ContainsKey("saveMode") && !data.ContainsKey("readOnly") &&
            !data.ContainsKey("visualSource") && !data.ContainsKey("textPaging") && !data.ContainsKey("sessionParts"),
            "Graphviz stages a read-only snapshot without nonstandard content or paging fields");
    }

    private static void CheckSaveMailbox(string fixture, string root)
    {
        string source = Path.Combine(fixture, "mailbox.txt");
        File.WriteAllText(source, "original");
        string directory;
        using (var request = PreviewRequest.Stage(source, root))
        {
            directory = Path.GetDirectoryName(request.RequestPath);
            string mailbox = Path.Combine(directory, "save.json"), staging = Path.Combine(directory, "save.tmp");
            const string first = "{\"revision\":1,\"body\":\"first\"}", retry = "{\"revision\":2,\"body\":\"retry\"}";
            File.WriteAllText(mailbox, first);
            string claimed = PreviewRequest.ClaimSaveCommand(mailbox);
            Require(claimed == Path.Combine(directory, "save.work") && !File.Exists(mailbox), "claim retires only the current mailbox entry");
            using (var reader = new StreamReader(File.Open(claimed, FileMode.Open, FileAccess.Read, FileShare.Read)))
            {
                File.WriteAllText(staging, retry);
                File.Move(staging, mailbox);
                Require(reader.ReadToEnd() == first, "a newer save uses a different path from the command being read");
            }
            File.Delete(claimed);
            Require(File.ReadAllText(mailbox) == retry, "cleaning the old command does not remove the retry");

            request.CheckSave();
            var reply = ReadSessionFile(request, "save-result.json");
            Require((int)reply["revision"] == 2 && (string)reply["status"] == "saved" &&
                File.ReadAllText(source) == "retry" && !File.Exists(claimed) && !File.Exists(mailbox),
                "the surviving retry is applied and acknowledged independently");

            File.WriteAllText(mailbox, "invalid JSON");
            request.CheckSave();
            Require(!File.Exists(claimed) && !File.Exists(mailbox) && File.ReadAllText(source) == "retry",
                "invalid payloads are discarded without writing the source");
            Require(Save(request, 3, "after invalid") == "saved", "invalid payload does not wedge the save mailbox");

            File.WriteAllText(claimed, first);
        }
        Require(!Directory.Exists(directory), "abandoned claims are cleared with the session");
    }

    private static void CheckTextAndActions(string fixture, string root)
    {
        string text = Path.Combine(fixture, "notes.txt");
        foreach (var encoding in new[] { new UnicodeEncoding(false, true), new UnicodeEncoding(true, true),
            new UnicodeEncoding(false, false), new UnicodeEncoding(true, false), Encoding.GetEncoding(54936) })
        {
            const string content = "preview example: 中文文本\r\n";
            File.WriteAllText(text, content, encoding);
            using (var request = PreviewRequest.Stage(text, root, cliActions: true))
            {
                var data = ReadRequest(root);
                Require((string)data["body"] == content.Replace("\r", "") && ReadOnlyReason(data) == "non-utf8" &&
                    (bool)data["openable"] && (bool)data["locatable"], "legacy encoding displays read-only with both CLI actions");
            }
        }
        foreach (var sample in new[] { new { Body = "a\rb\n", Reason = "mixed-line-endings" }, new { Body = "a\rb\r", Reason = "cr-line-endings" },
            new { Body = new string('a', 8193), Reason = "truncated" } })
        {
            File.WriteAllText(text, sample.Body);
            using (PreviewRequest.Stage(text, root)) Require(ReadOnlyReason(ReadRequest(root)) == sample.Reason, "newline/truncation reason");
        }
        string hard = Path.Combine(fixture, "hard.txt");
        File.WriteAllText(text, "stable");
        Require(CreateHardLink(hard, text, IntPtr.Zero), "hard link fixture");
        using (PreviewRequest.Stage(text, root)) Require(ReadOnlyReason(ReadRequest(root)) == "hard-link", "hard link reason");
        File.Delete(hard);
        using (PreviewRequest.Stage(text, root, readOnly: true))
            Require(ReadOnlyReason(ReadRequest(root)) == "requested-read-only", "requested read-only reason");

        foreach (var example in new[] { new { Ext = "json", Body = "{\"value\":1}" }, new { Ext = "jsonc", Body = "{ /* value */ \"value\":1, }" },
            new { Ext = "yaml", Body = "value: 1" }, new { Ext = "toml", Body = "value = 1" }, new { Ext = "ini", Body = "[test]\nvalue=1" } })
            foreach (bool cli in new[] { false, true })
            {
                string path = Path.Combine(fixture, "config." + example.Ext);
                File.WriteAllText(path, example.Body, Encoding.UTF8);
                using (var request = PreviewRequest.Stage(path, root, cliActions: cli))
                    Require((bool)ReadRequest(root)["editable"] && Save(request, 1, example.Body.Replace('1', '2')) == "saved" &&
                        File.ReadAllText(path) == example.Body.Replace('1', '2'), "structured write-back shares the same broker");
            }

        foreach (string ext in "tsx jsx html css scss less xml sql rs go java cs cpp c h hpp bat cmd vue svelte".Split(' '))
        {
            string path = Path.Combine(fixture, "manual." + ext);
            File.WriteAllText(path, "manual preview");
            using (PreviewRequest.Stage(path, root, cliActions: true))
            {
                var data = ReadRequest(root);
                Require((string)data["saveMode"] == "manual", "manual whitelist: " + ext);
                if (ext == "bat" || ext == "cmd") Require(!(bool)data["openable"], "CLI never launches command scripts");
            }
        }
        string svg = Path.Combine(fixture, "image.svg");
        File.WriteAllText(svg, "<svg xmlns=\"http://www.w3.org/2000/svg\" />");
        using (PreviewRequest.Stage(svg, root))
        {
            var data = ReadRequest(root);
            Require(ReadOnlyReason(data) == "unsupported-extension" && data.ContainsKey("visualSource") &&
                !data.ContainsKey("image"), "SVG stays inert and opts into a future sanitized image lane");
        }
        File.SetAttributes(text, FileAttributes.Offline);
        using (PreviewRequest.Stage(text, root, cliActions: true)) RequireNotice(ReadRequest(root), "limit", "cloud-only");
        File.SetAttributes(text, FileAttributes.Normal);
        var originalAcl = File.GetAccessControl(text);
        var denied = File.GetAccessControl(text);
        using (var identity = WindowsIdentity.GetCurrent())
            denied.AddAccessRule(new FileSystemAccessRule(identity.User, FileSystemRights.ReadData, AccessControlType.Deny));
        try
        {
            File.SetAccessControl(text, denied);
            Require(PreviewCli.LocalPath(text) == text, "denied read permission is not a CLI path error");
            using (PreviewRequest.Stage(text, root, cliActions: true))
                RequireNotice(ReadRequest(root), "failed", "file-unavailable");
        }
        finally { File.SetAccessControl(text, originalAcl); }
    }

    private static string ReadOnlyReason(Dictionary<string, object> data)
    {
        Require(!data.ContainsKey("editable") && !data.ContainsKey("saveMode"), "reason is only published for noneditable text");
        return (string)((Dictionary<string, object>)data["readOnly"])["readOnlyReason"];
    }

    private static void CheckTopLevel(string fixture, string root)
    {
        string folder = Directory.CreateDirectory(Path.Combine(fixture, "folder")).FullName;
        string big = Directory.CreateDirectory(Path.Combine(folder, ".git")).FullName;
        for (int i = 0; i < 520; i++) File.WriteAllText(Path.Combine(folder, "top-" + i.ToString("D3") + ".txt"), "7 bytes");
        for (int i = 0; i < 12; i++) File.WriteAllText(Path.Combine(big, "child-" + i + ".txt"), "subdir");
        string cloud = Path.Combine(folder, "cloud.txt");
        File.WriteAllText(cloud, "cloud");
        File.SetAttributes(cloud, FileAttributes.Offline);
        var tail = new List<PreviewOverview.Row>();
        var overview = PreviewOverview.Folder(folder, fixture, () => true, tail.Add, 2, 1);
        Require(overview.truncated && overview.TopCount == 522 && overview.entries[1].cloud &&
            tail.Last().size == 7 && tail.Last().modified > 0,
            "top-level listing survives exhausted recursive budget and shows cloud metadata");
        using (var request = PreviewRequest.Stage(folder, root))
        {
            var data = ReadRequest(root);
            var pages = (Dictionary<string, object>)data["folderPages"];
            string json = File.ReadAllText(Path.Combine(Path.GetDirectoryName(request.RequestPath), "folder-page-2.json"));
            Require((int)pages["count"] == 2 && (int)pages["total"] == 522 &&
                new JavaScriptSerializer().Deserialize<ArrayList>(json).Count == 22, "legacy first 500 rows plus complete paged top-level listing");
        }
        using (var request = PreviewRequest.Stage(folder, root, sessionParts: true))
        {
            var before = (List<PreviewOverview.Row>)request.RequestFolderPart("folder-page", 1, () => true);
            var stats = (PreviewOverview.Summary)request.RequestFolderPart("folder-stats", 0, () => true);
            var after = (List<PreviewOverview.Row>)request.RequestFolderPart("folder-page", 1, () => true);
            Require(before[0].sizeKnown == false && after[0].name == ".git" && after[0].size == 72 &&
                !stats.truncated && stats.total == 534 && stats.bytes == 520 * 7 + 5 + 72,
                "session totals count descendants once; prior page objects are immutable");
        }
        File.SetAttributes(cloud, FileAttributes.Normal);
        // Cross both the sort-run boundary and the old 5000-item summary cap.
        // Compare every position, not just page lengths: loss, duplication or
        // a differently sorted run must fail, including the partial tail page.
        for (int i = 4580; i >= 0; --i)
        {
            using (File.Create(Path.Combine(folder, "mix-" + i.ToString("D4") + ".txt"))) { }
            if (i == 3500)
            {
                var measured = PreviewOverview.Folder(folder, fixture, () => true, milliseconds: 10000);
                Require(!measured.truncated && measured.entries[0].name == ".git" && measured.entries[0].size == 72 &&
                    measured.bytes == 520 * 7 + 5 + 72, "spilled folder index joins recursive totals exactly once");
            }
        }
        var expected = Directory.GetFiles(folder).Select(Path.GetFileName).OrderBy(n => n, StringComparer.OrdinalIgnoreCase)
            .ThenBy(n => n, StringComparer.Ordinal).ToList();
        expected.Insert(0, ".git");
        CheckSessionFolderPages(folder, root, expected);
        using (var request = PreviewRequest.Stage(folder, root))
        {
            var data = ReadRequest(root);
            var stats = (Dictionary<string, object>)data["overview"];
            var pages = (Dictionary<string, object>)data["folderPages"];
            var names = new List<string>();
            var serializer = new JavaScriptSerializer();
            string dir = Path.GetDirectoryName(request.RequestPath);
            for (int page = 1; page <= (int)pages["count"]; ++page)
            {
                var rows = page == 1 ? (ArrayList)stats["entries"] :
                    serializer.Deserialize<ArrayList>(File.ReadAllText(Path.Combine(dir, "folder-page-" + page + ".json")));
                Require(rows.Count == Math.Min(500, expected.Count - names.Count), "complete v1 folder page");
                foreach (Dictionary<string, object> item in rows) names.Add((string)item["name"]);
            }
            Require(names.SequenceEqual(expected) && (int)pages["total"] == expected.Count &&
                (int)stats["total"] == 5000 && (bool)stats["truncated"] &&
                !Directory.EnumerateFiles(dir, "index-*.tmp").Any(), "spilled folder pages exactly match the complete sorted listing");
        }
        // Cancel mid-compaction; every exclusive temporary run closes even on unwinding.
        bool cancelled = false;
        int remaining = int.MaxValue;
        try
        {
            using (var index = new FolderIndex(fixture, () => --remaining > 0))
            {
                for (int i = 0; i < FolderIndex.BatchRows * 2; ++i) index.Add(new PreviewOverview.Row { name = "a" + i });
                remaining = 11;
                index.Add(new PreviewOverview.Row { name = "last" });
            }
        }
        catch (TimeoutException) { cancelled = true; }
        Require(cancelled && !Directory.EnumerateFiles(fixture, "index-*.tmp").Any(), "cancellation cleans every partial merge run");
        remaining = Int32.MaxValue;
        cancelled = false;
        try
        {
            using (var index = new FolderIndex(fixture, () => --remaining > 0))
            {
                for (int i = 2200; i > 0; --i) index.Add(new PreviewOverview.Row { name = "part-" + i });
                remaining = 4;
                using (index.Freeze()) { }
            }
        }
        catch (TimeoutException) { cancelled = true; }
        Require(cancelled && !Directory.EnumerateFiles(fixture, "index-*.tmp").Any(), "cancelling final sort/offset construction releases every run");
        string adjacent = Directory.CreateDirectory(Path.Combine(fixture, "neighbors")).FullName;
        foreach (string name in new[] { "item2.txt", "item3.txt", "item9.bin", "item10.txt", "item11.txt" })
            File.WriteAllText(Path.Combine(adjacent, name), name);
        File.SetAttributes(Path.Combine(adjacent, "item3.txt"), FileAttributes.Hidden);
        var result = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(
            new JavaScriptSerializer().Serialize(PreviewRequest.Neighbors(Path.Combine(adjacent, "item10.txt"))));
        Require((string)result["previous"] == Path.Combine(adjacent, "item2.txt") &&
            (string)result["next"] == Path.Combine(adjacent, "item11.txt"), "natural sort skips hidden and unsupported siblings");
    }

    private static void CheckSessionFolderPages(string source, string root, List<string> expected)
    {
        int candidates = 0;
        var prefix = PreviewOverview.FirstFolder(source, () => ++candidates <= PreviewOverview.FirstFolderCandidates);
        Require(prefix.entries.Count == candidates && candidates == PreviewOverview.FirstFolderCandidates, "prepare never scans beyond its candidate budget");
        using (var request = PreviewRequest.Stage(source, root, sessionParts: true))
        {
            string dir = Path.GetDirectoryName(request.RequestPath);
            var payload = ReadRequestDirectory(dir);
            var first = (Dictionary<string, object>)payload["overview"];
            Require(payload.ContainsKey("sessionParts") && !payload.ContainsKey("folderPages") &&
                ((ArrayList)first["entries"]).Count == PreviewOverview.FirstFolderCandidates && (bool)first["truncated"] &&
                !Directory.EnumerateFiles(dir, "index-*.tmp").Any() && !Directory.EnumerateFiles(dir, "folder-page-*").Any(),
                "negotiated prepare publishes only a bounded, provisional prefix without index or page files");

            int checks = 0;
            bool cancelled = false;
            try { request.RequestFolderPart("folder-index", 0, () => ++checks <= 1600); }
            catch (TimeoutException) { cancelled = true; }
            Require(cancelled && !Directory.EnumerateFiles(dir, "index-*.tmp").Any(),
                "cancel after first spill deletes partial runs and does not cache a partial snapshot");

            var serializer = new JavaScriptSerializer();
            var index = serializer.Deserialize<Dictionary<string, object>>(
                serializer.Serialize(request.RequestFolderPart("folder-index", 0, () => true)));
            int count = (int)index["count"];
            var listed = ((ArrayList)index["entries"]).Cast<Dictionary<string, object>>().Select(r => (string)r["name"]).ToList();
            for (int page = 2; page <= count; ++page)
                listed.AddRange(((List<PreviewOverview.Row>)request.RequestFolderPart("folder-page", page, () => true)).Select(r => r.name));
            Require((int)index["total"] == expected.Count && listed.SequenceEqual(expected) &&
                !Directory.EnumerateFiles(dir, "folder-page-*").Any() && Directory.EnumerateFiles(dir, "index-*.tmp").Count() == 1,
                "all sorted session pages match v1 exactly using one compact lease, no staged page collection");
            Require(((List<PreviewOverview.Row>)request.RequestFolderPart("folder-page", 1, () => true))[0].name == expected[0],
                "evicted first page is read from the same final order, not the provisional prefix");
            bool rejected = false;
            try { request.RequestFolderPart("folder-page", count + 1, () => true); }
            catch (ArgumentOutOfRangeException) { rejected = true; }
            Require(rejected, "out-of-range session page rejected");
            bool wrongSource = false;
            try { request.RequestFolderPart(dir, dir, "folder-stats", 0, () => true); }
            catch (InvalidOperationException) { wrongSource = true; }
            Require(wrongSource, "a request cannot select a different source");
            request.ReleaseSessionFolder();
            Require(!Directory.EnumerateFiles(dir, "index-*.tmp").Any(), "release removes compact index immediately");
            rejected = false;
            try { request.RequestFolderPart("folder-page", 1, () => true); }
            catch (InvalidOperationException) { rejected = true; }
            Require(rejected, "a released lease cannot produce new pages");
        }
        using (var request = PreviewRequest.Stage(source, root, sessionParts: true))
        using (var spilled = new System.Threading.ManualResetEvent(false))
        using (var resume = new System.Threading.ManualResetEvent(false))
        {
            Exception stopped = null;
            int checks = 0;
            var reader = new System.Threading.Thread(() => {
                try { request.RequestFolderPart("folder-index", 0, () => {
                    if (++checks == 1700) { spilled.Set(); resume.WaitOne(5000); }
                    return true;
                }); }
                catch (Exception error) { stopped = error; }
            }) { IsBackground = true };
            reader.Start();
            try
            {
                Require(spilled.WaitOne(5000), "in-flight index reaches its first spilled run");
                request.ReleaseSessionFolder();
            }
            finally { resume.Set(); reader.Join(5000); }
            Require(stopped is TimeoutException && !Directory.EnumerateFiles(Path.GetDirectoryName(request.RequestPath), "index-*.tmp").Any(),
                "close cancels a running producer and drops its spill before the worker exits");
        }
    }

    private static Dictionary<string, object> ExtractEntry(PreviewRequest request, long revision, int index)
    {
        string dir = Path.GetDirectoryName(request.RequestPath);
        File.WriteAllText(Path.Combine(dir, "ready"), "");
        File.WriteAllText(Path.Combine(dir, "archive-entry.json"), "{\"revision\":" + revision + ",\"index\":" + index + "}");
        request.CheckArchiveEntry(() => true);
        return new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(File.ReadAllText(Path.Combine(dir, "archive-entry-result.json")));
    }

    private static Dictionary<string, object> ReadSessionFile(PreviewRequest request, string name)
    {
        return new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(
            File.ReadAllText(Path.Combine(Path.GetDirectoryName(request.RequestPath), name)));
    }

    private static void WriteSessionFile(PreviewRequest request, string name, string value)
    {
        File.WriteAllText(Path.Combine(Path.GetDirectoryName(request.RequestPath), name), value);
    }

    private static string OfferReplacement(PreviewRequest request, string worker, string action, string command, string status,
        int steps = 1)
    {
        WriteSessionFile(request, action + ".json", command);
        Require(request.CheckReplacement(worker, () => {}, () => true) == null,
            "a proposal does not take over before the viewer acknowledges it");
        var reply = ReadSessionFile(request, action + "-result.json");
        var sent = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(command);
        Require(Object.Equals(reply["revision"], sent["revision"]) && (string)reply["status"] == status,
            action + " returns " + status + " for revision " + sent["revision"]);
        if (action == "navigate" && status == "ok")
            Require(steps == 1 ? !reply.ContainsKey("steps") : Object.Equals(reply["steps"], steps),
                "navigation reports the numeric selection distance only when it exceeds one");
        return (string)reply["request"];
    }

    private static PreviewRequest AcceptReplacement(PreviewRequest request, string worker, string id)
    {
        Guid parsed;
        Require(Guid.TryParseExact(id, "D", out parsed) && request.AwaitingReplacement &&
            request.CheckReplacement(worker, () => {}, () => true) == null, "a staged sibling remains pending before ready");
        File.WriteAllText(Path.Combine(Path.GetDirectoryName(Path.GetDirectoryName(request.RequestPath)), id, "ready"), "");
        var adopted = request.CheckReplacement(worker, () => {}, () => true);
        Require(adopted != null && !request.AwaitingReplacement && Path.GetFileName(Path.GetDirectoryName(adopted.RequestPath)) == id,
            "acknowledgement transfers the successor lease to the active session");
        return adopted;
    }

    private static void CheckCliPipeNames()
    {
        // Same UTF-16 hash vectors as cliPipeNames in LauncherTests.cpp.
        const string prefix = "D:\\aZ\u00e9\u4e2d\u6587\U0001f600\\", tail = "\\Host.ExE";
        int[] lengths = { 32, 85, 86, 127, 128, 129, 259, 260, 32767 };
        string[] hashes = {
            "cce34a4c6ffac4ac", "e8fa0848e04edf71", "6b8b55d5354a64be",
            "02bc2a2ef1c3082b", "29c0bd41d1e238cc", "da5587bd0f574245",
            "f54f92e0a15b5a57", "e2943f4ce85973d0", "0e91b9a0a29370ab"
        };
        using (var identity = WindowsIdentity.GetCurrent())
        {
            var user = identity.User;
            for (int i = 0; i < lengths.Length; ++i)
            {
                int pad = lengths[i] - prefix.Length - tail.Length;
                string path = prefix + new string('q', pad) + tail;
                string upper = "D:\\AZ\u00c9\u4e2d\u6587\U0001f600\\" + new string('Q', pad) + "\\HOST.EXE";
                string expected = "FlashPeek.Cli.v1." + user.Value + ".42." + hashes[i];
                Require(PreviewRequestHost.CliPipe.Name(path, user, 42) == expected &&
                    PreviewRequestHost.CliPipe.Name(upper, user, 42) == expected,
                    "CLI pipe name matches native casing and UTF-16 hash at length " + lengths[i]);
            }
        }
        Console.WriteLine("CLI pipe-name parity passed (9 lengths, mixed and uppercase paths).");
    }

    private static void CheckWideDirectoryNavigation(string workspace, string root, string worker)
    {
        string folder = Directory.CreateDirectory(Path.Combine(workspace, "wide-navigation")).FullName;
        Func<int, string> file = i => Path.Combine(folder, "item" + i + ".txt");
        for (int i = 0; i < 6000; ++i) File.WriteAllText(file(i), "sample");
        int checks = 0;
        Require(PreviewRequest.Neighbors(file(2500), () => ++checks < 3, filesOnly: true) == null && checks == 3,
            "wide scan discards partial neighbors when cancelled mid-enumeration");
        checks = 0;
        Require(PreviewRequest.Neighbors(file(2500), () => { ++checks; return true; }, filesOnly: true).next == file(2501) &&
            checks < 64, "wide scan completes with sampled rather than per-file cancellation checks");

        const string forward = "{\"revision\":1,\"direction\":\"next\"}";
        var request = PreviewRequest.Stage(file(2500), root);
        try
        {
            double[] elapsed = new double[6];
            for (int step = 0; step < elapsed.Length; ++step)
            {
                WriteSessionFile(request, "ready", "");
                var clock = Stopwatch.StartNew();
                var id = OfferReplacement(request, worker, "navigate", forward, "ok");
                elapsed[step] = clock.Elapsed.TotalMilliseconds;
                var next = AcceptReplacement(request, worker, id);
                Require(next.Original == file(2501 + step), "wide-directory paging follows natural order");
                request.Dispose();
                request = next;
            }
            var warm = elapsed.Skip(1).OrderBy(ms => ms).ToArray();
            Require(elapsed[0] < 1500 && warm[2] < 100, "wide directory pages within a CI-tolerant latency budget");
            Console.WriteLine("6,000-file navigation: first {0:F2} ms, warm median {1:F2} ms.", elapsed[0], warm[2]);

            // Preserve the metadata stamp to force validation of the cached
            // target rather than letting the timestamp alone invalidate it.
            request.Dispose();
            DateTime modified = Directory.GetLastWriteTimeUtc(folder);
            File.Delete(file(2507));
            Directory.SetLastWriteTimeUtc(folder, modified);
            request = PreviewRequest.Stage(file(2506), root);
            WriteSessionFile(request, "ready", "");
            var rebuiltId = OfferReplacement(request, worker, "navigate", forward, "ok");
            var rebuilt = AcceptReplacement(request, worker, rebuiltId);
            request.Dispose();
            request = rebuilt;
            Require(request.Original == file(2508), "missing cached target triggers a rescan");

            request.Dispose();
            File.WriteAllText(file(2507), "restored");
            Directory.SetLastWriteTimeUtc(folder, modified.AddSeconds(2));
            request = PreviewRequest.Stage(file(2508), root);
            WriteSessionFile(request, "ready", "");
            var restoredId = OfferReplacement(request, worker, "navigate",
                "{\"revision\":1,\"direction\":\"previous\"}", "ok");
            var restored = AcceptReplacement(request, worker, restoredId);
            request.Dispose();
            request = restored;
            Require(request.Original == file(2507), "directory timestamp invalidates an otherwise usable index");

            WriteSessionFile(request, "navigate.json", forward);
            bool vetoed = false;
            Require(request.CheckReplacement(worker, () => {}, () => {
                if (!request.Has("navigate-result.json.tmp")) return true;
                vetoed = true;
                return false;
            }) == null && vetoed && !request.AwaitingReplacement &&
                !request.Has("navigate-result.json") && !request.Has("navigate-result.json.tmp"),
                "authority lost at publication discards even a fully staged cached neighbor");
        }
        finally { request.Dispose(); }
        Require(EmptyStaging(root), "wide-directory navigation leaves no staging behind");
    }

    private static void CheckBackgroundReplacement(string workspace, string root, string worker)
    {
        string folder = Directory.CreateDirectory(Path.Combine(workspace, "async-navigation")).FullName;
        string first = Path.Combine(folder, "1.txt"), second = Path.Combine(folder, "2.md");
        File.WriteAllText(first, "original");
        File.WriteAllText(second, "# next");
        foreach (string outcome in new[] { "adopted", "superseded", "closed" })
        using (var wake = new AutoResetEvent(false))
        {
            var request = PreviewRequest.Stage(first, root);
            try
            {
                WriteSessionFile(request, "ready", "");
                WriteSessionFile(request, "navigate.json", "{\"revision\":1,\"direction\":\"next\"}");
                Require(request.CheckReplacement(worker, () => wake.Set(), () => true, backgroundAuthority: 1) == null &&
                    request.AwaitingReplacement && !request.Has("navigate-result.json"),
                    "the service can continue while replacement preparation is outstanding");
                if (outcome == "closed")
                {
                    WriteSessionFile(request, "closed", "");
                    request.Retire();
                    request = null;
                    continue;
                }
                Require(wake.WaitOne(10000), "prepared replacement wakes the service loop");
                int authority = outcome == "superseded" ? 2 : 1;
                Require(request.CheckReplacement(worker, () => wake.Set(), () => true, backgroundAuthority: authority) == null,
                    "a prepared candidate never adopts itself");
                if (outcome == "superseded")
                    Require(!request.Has("navigate-result.json"), "a newer Explorer gesture vetoes stale preparation");
                else
                {
                    var reply = ReadSessionFile(request, "navigate-result.json");
                    Require(Object.Equals(reply["status"], "ok"), "the current authority publishes the staged sibling");
                    using (var adopted = AcceptReplacement(request, worker, (string)reply["request"]))
                        Require(adopted.Original == second, "background navigation preserves the authorized target");
                }
            }
            finally
            {
                if (request != null) request.Dispose();
                PreviewRequest.DrainRetirements();
                Require(EmptyStaging(root), "retirement cleans the old request and any unadopted candidate");
            }
        }
    }

    private static void CheckSessionReplacement(string fixture, string root, string worker)
    {
        string folder = Directory.CreateDirectory(Path.Combine(fixture, "session-files")).FullName;
        string first = Path.Combine(folder, "item2.txt"), second = Path.Combine(folder, "item10.txt"),
            third = Path.Combine(folder, "item11.txt"), hidden = Path.Combine(folder, "item3.txt");
        foreach (var path in new[] { first, second, third, hidden, Path.Combine(folder, "item4.bin") })
            File.WriteAllText(path, Path.GetFileName(path));
        File.SetAttributes(hidden, FileAttributes.Hidden);
        Directory.CreateDirectory(Path.Combine(folder, "item5"));
        foreach (bool cli in new[] { false, true })
        {
            using (var start = PreviewRequest.Stage(first, root, readOnly: cli, language: "zh", cliActions: cli))
            {
                var opening = ReadSessionFile(start, "request.previewreq");
                Require(!opening.ContainsKey("explorerSelection"), "single-file and CLI requests do not advertise Explorer selection");
                var flags = (Dictionary<string, object>)opening["navigable"];
                Require((bool)flags["previous"] && (bool)flags["next"], "navigation is advertised without a first-screen directory scan");
                WriteSessionFile(start, "ready", "");
                Require(OfferReplacement(start, worker, "navigate", "{\"revision\":1,\"direction\":\"previous\"}", "unavailable") == null,
                    "directory boundary never wraps");
                OfferReplacement(start, worker, "navigate", "{\"revision\":2,\"direction\":\"next\",\"path\":\"elsewhere\"}", "invalid");
                WriteSessionFile(start, "navigate.json", "{\"revision\":2,\"direction\":\"next\"}");
                Require(start.CheckReplacement(worker, () => {}, () => true) == null && !start.AwaitingReplacement,
                    "stale command cannot overwrite a reply or stage a successor");
                var id = OfferReplacement(start, worker, "navigate", "{\"revision\":3,\"direction\":\"next\"}", "ok");
                using (var middle = AcceptReplacement(start, worker, id))
                {
                    var payload = ReadSessionFile(middle, "request.previewreq");
                    Require(middle.Original == second && (string)payload["body"] == "item10.txt" &&
                        (bool)payload["zh"] && (bool)payload["locatable"] && payload.ContainsKey("editable") != cli,
                        "natural ordering skips hidden, unsupported and directory entries, preserving entry-point options");
                    var rejected = OfferReplacement(middle, worker, "navigate", "{\"revision\":1,\"direction\":\"previous\"}", "ok");
                    string rejectedDir = Path.Combine(root, rejected);
                    File.WriteAllText(Path.Combine(rejectedDir, "blocked"), "");
                    Require(middle.CheckReplacement(worker, () => {}, () => true) == null &&
                        !Directory.Exists(rejectedDir) && File.Exists(middle.RequestPath), "blocked handoff keeps the active snapshot");
                    var forward = OfferReplacement(middle, worker, "navigate", "{\"revision\":2,\"direction\":\"next\"}", "ok");
                    using (var end = AcceptReplacement(middle, worker, forward))
                    {
                        Require(end.Original == third, "second navigation advances from the newly active file");
                        var back = OfferReplacement(end, worker, "navigate", "{\"revision\":1,\"direction\":\"previous\"}", "ok");
                        using (var previous = AcceptReplacement(end, worker, back))
                            Require(previous.Original == second, "previous returns from the end");
                    }
                }
            }
            using (var start = PreviewRequest.Stage(third, root, cliActions: cli))
            {
                Require((bool)ReadSessionFile(start, "request.previewreq")["reloadable"], "editable text exposes reload");
                WriteSessionFile(start, "ready", "");
                File.WriteAllText(third, "external");
                Require(Save(start, 1, "draft") == "conflict", "external writes cannot be overwritten by a stale draft");
                File.Delete(third);
                OfferReplacement(start, worker, "reload", "{\"revision\":1}", "failed");
                Require(!start.AwaitingReplacement && File.Exists(start.RequestPath), "unavailable disk file keeps the conflict snapshot");
                File.WriteAllText(third, "latest disk version");
                var id = OfferReplacement(start, worker, "reload", "{\"revision\":2}", "ok");
                using (var refreshed = AcceptReplacement(start, worker, id))
                {
                    Require(refreshed.Original == third && (string)ReadSessionFile(refreshed, "request.previewreq")["body"] ==
                        "latest disk version" && File.ReadAllText(third) == "latest disk version", "reload reads rather than writes the original");
                    Require(Save(refreshed, 1, "new draft") == "saved" && File.ReadAllText(third) == "new draft",
                        "reloaded editor saves against the new disk baseline");
                }
            }
            File.WriteAllText(third, "item11.txt");
        }
    }

    private static Dictionary<string, object> WaitSourceChange(PreviewRequest request, AutoResetEvent wake, int timeout)
    {
        var clock = Stopwatch.StartNew();
        while (clock.ElapsedMilliseconds < timeout)
        {
            request.CheckSourceChange();
            if (request.Has("source-change-result.json")) return ReadSessionFile(request, "source-change-result.json");
            wake.WaitOne((int)Math.Max(0, timeout - clock.ElapsedMilliseconds));
        }
        return null;
    }

    private static void CheckSourceChanges(string fixture, string root, string worker)
    {
        string path = Path.Combine(fixture, "live-source.md");
        File.WriteAllText(path, "# First");
        using (var wake = new AutoResetEvent(false))
        using (var request = PreviewRequest.Stage(path, root))
        {
            var opening = ReadSessionFile(request, "request.previewreq");
            Require(Object.Equals(true, opening["sourceChanges"]), "the active source opts into live notification");
            WriteSessionFile(request, "ready", "");
            request.Watch(() => wake.Set());
            Require(Save(request, 1, "# Own save") == "saved" && WaitSourceChange(request, wake, 450) == null,
                "acknowledged internal save must not be published as an external change");

            string external = path + ".replacement";
            File.WriteAllText(external, "# Replaced by another program");
            File.Replace(external, path, null);
            var result = WaitSourceChange(request, wake, 4000);
            Require(result != null && (int)result["revision"] == 1 && (string)result["status"] == "changed",
                "an atomic external replacement wakes the file watcher");
            Require(Save(request, 2, "# Unsaved draft") == "conflict", "external notification never advances write authority");

            string mailbox = Path.Combine(Path.GetDirectoryName(request.RequestPath), "source-change-result.json");
            File.Delete(mailbox);
            File.Delete(path);
            result = WaitSourceChange(request, wake, 4000);
            Require(result != null && (int)result["revision"] == 2 && (string)result["status"] == "unavailable",
                "deletion reports unavailable without dropping the last request");
            OfferReplacement(request, worker, "reload", "{\"revision\":1}", "failed");
            File.Delete(mailbox);
            File.WriteAllText(path, "# Recreated");
            result = WaitSourceChange(request, wake, 4000);
            Require(result != null && (int)result["revision"] == 3 && (string)result["status"] == "changed",
                "reappearance on the same path is reported as a new change");
            using (var next = AcceptReplacement(request, worker, OfferReplacement(request, worker, "reload", "{\"revision\":2}", "ok")))
                Require((string)ReadSessionFile(next, "request.previewreq")["body"] == "# Recreated", "reload stages the recovered text");
        }

        using (var wake = new AutoResetEvent(false))
        using (var request = PreviewRequest.Stage(path, root, readOnly: true, strictAccess: true, cliActions: true))
        using (File.Open(path, FileMode.Open, FileAccess.ReadWrite, FileShare.None))
        {
            WriteSessionFile(request, "ready", "");
            request.Watch(() => wake.Set());
            var result = WaitSourceChange(request, wake, 4000);
            Require(result != null && (string)result["status"] == "unavailable", "an unreadable source retains its staged snapshot");
            OfferReplacement(request, worker, "reload", "{\"revision\":1}", "failed");
        }

        string raster = Path.Combine(fixture, "live-source.png");
        using (var first = new System.Drawing.Bitmap(8, 6)) first.Save(raster, System.Drawing.Imaging.ImageFormat.Png);
        using (var wake = new AutoResetEvent(false))
        using (var request = PreviewRequest.Stage(raster, root, worker, strictAccess: true, readOnly: true, cliActions: true))
        {
            WriteSessionFile(request, "ready", "");
            request.Watch(() => wake.Set());
            File.Delete(raster);
            using (var updated = new System.Drawing.Bitmap(10, 6)) updated.Save(raster, System.Drawing.Imaging.ImageFormat.Png);
            var result = WaitSourceChange(request, wake, 4000);
            Require(result != null && (string)result["status"] == "changed", "the same protocol detects a read-only CLI image change");
            using (var next = AcceptReplacement(request, worker, OfferReplacement(request, worker, "reload", "{\"revision\":1}", "ok")))
                Require(Convert.ToInt32(ReadSessionFile(next, "request.previewreq")["width"]) == 10, "reload stages the new raster, not its cached predecessor");
        }
    }

    private static void CheckLinkedReload(string fixture, string root, string worker)
    {
        var target = Directory.CreateDirectory(Path.Combine(fixture, "reload-source")).FullName;
        var other = Directory.CreateDirectory(Path.Combine(fixture, "other-source")).FullName;
        string alias = Path.Combine(fixture, "linked-reload"), original = Path.Combine(alias, "note.md");
        string path = Path.Combine(target, "note.md");
        File.WriteAllText(path, "# Old");
        File.WriteAllText(Path.Combine(other, "note.md"), "# Different target");
        CreateJunction(alias, target);
        try
        {
            using (var wake = new AutoResetEvent(false))
            using (var first = PreviewRequest.Stage(original, root))
            {
                WriteSessionFile(first, "ready", "");
                first.Watch(() => wake.Set());
                File.WriteAllText(path + ".new", "# Updated");
                File.Replace(path + ".new", path, null);
                var change = WaitSourceChange(first, wake, 4000);
                Require(change != null && (string)change["status"] == "changed", "the linked source notifies an atomic save");
                using (var next = AcceptReplacement(first, worker, OfferReplacement(first, worker, "reload", "{\"revision\":1}", "ok")))
                {
                    var data = ReadSessionFile(next, "request.previewreq");
                    Require(next.Original == original && (string)data["body"] == "# Updated" &&
                        (string)data["readOnlyReason"] == "directory-link" && !data.ContainsKey("editable") &&
                        !data.ContainsKey("saveMode"), "linked reload keeps the alias and read-only preview");
                    WriteSessionFile(next, "save.json", "{\"revision\":1,\"body\":\"must not write\"}");
                    next.CheckSave();
                    Require(!next.Has("save-result.json") && File.ReadAllText(path) == "# Updated", "linked reload grants no save authority");

                    File.Move(path, path + ".held");
                    try
                    {
                        Require(OfferReplacement(next, worker, "reload", "{\"revision\":1}", "unavailable") == null &&
                            !next.AwaitingReplacement && (string)ReadSessionFile(next, "request.previewreq")["body"] == "# Updated",
                            "a missing linked file is unavailable and keeps the last preview");
                    }
                    finally { File.Move(path + ".held", path); }
                    Directory.Delete(alias); // Remove only the junction.
                    CreateJunction(alias, other);
                    next.Watch(() => wake.Set()); // Revalidate the completed remap, not a transient missing path.
                    change = WaitSourceChange(next, wake, 4000);
                    Require(change != null && (string)change["status"] == "unavailable",
                        "a redirected alias is unavailable, not a change to the authorized source");
                    Require(OfferReplacement(next, worker, "reload", "{\"revision\":2}", "unavailable") == null &&
                        !next.AwaitingReplacement, "a retargeted junction cannot publish a different file");
                    Directory.Delete(alias);
                    Directory.CreateDirectory(alias);
                    File.WriteAllText(original, "# Now an ordinary path");
                    Require(OfferReplacement(next, worker, "reload", "{\"revision\":3}", "unavailable") == null &&
                        !next.AwaitingReplacement && (string)ReadSessionFile(next, "request.previewreq")["body"] == "# Updated",
                        "removing the link cannot upgrade access or replace the last preview");
                }
            }
        }
        finally
        {
            if (Directory.Exists(alias) && (File.GetAttributes(alias) & FileAttributes.ReparsePoint) != 0)
                Directory.Delete(alias);
        }
    }

    private static void CheckLinkedIdentityReplacement(string fixture, string root, string worker)
    {
        foreach (bool replaceJunction in new[] { true, false })
        {
            string area = Directory.CreateDirectory(Path.Combine(fixture, replaceJunction ? "new-junction" : "new-directory")).FullName;
            string target = Path.Combine(area, "target"), alias = Path.Combine(area, "alias");
            string parent = Directory.CreateDirectory(Path.Combine(target, "docs")).FullName;
            string path = Path.Combine(parent, "note.md"), original = Path.Combine(alias, "docs", "note.md");
            File.WriteAllText(path, "# Same file");
            CreateJunction(alias, target);
            try
            {
                using (var wake = new AutoResetEvent(false))
                using (var request = PreviewRequest.Stage(original, root))
                {
                    WriteSessionFile(request, "ready", "");
                    // Keep the old directory entry alive: the replacement must have a different file ID.
                    // The file itself and both the alias and resolved path strings remain identical.
                    if (replaceJunction)
                    {
                        Directory.Move(alias, alias + "-old");
                        CreateJunction(alias, target);
                    }
                    else
                    {
                        Directory.Move(parent, parent + "-old");
                        Directory.CreateDirectory(parent);
                        File.Move(Path.Combine(parent + "-old", "note.md"), path);
                    }
                    Require(File.ReadAllText(original) == "# Same file", "identity swap preserves the readable source");
                    request.Watch(() => wake.Set());
                    var change = WaitSourceChange(request, wake, 4000);
                    Require(change != null && (string)change["status"] == "unavailable",
                        "a replaced " + (replaceJunction ? "junction" : "resolved parent") + " invalidates source notification");
                    Require(OfferReplacement(request, worker, "reload", "{\"revision\":1}", "unavailable") == null &&
                        !request.AwaitingReplacement && (string)ReadSessionFile(request, "request.previewreq")["body"] == "# Same file",
                        "matching path strings and leaf identity cannot authorize a reload across a directory identity change");
                }
            }
            finally
            {
                if (Directory.Exists(alias)) Directory.Delete(alias);
                if (Directory.Exists(alias + "-old")) Directory.Delete(alias + "-old");
            }
        }
    }

    private static void CheckLinkedMarkdownChild(string fixture, string root)
    {
        string area = Directory.CreateDirectory(Path.Combine(fixture, "linked-markdown")).FullName;
        string docs = Path.Combine(area, "docs"), alias = Path.Combine(area, "alias");
        string guide = Directory.CreateDirectory(Path.Combine(docs, "guide")).FullName;
        string sub = Directory.CreateDirectory(Path.Combine(docs, "sub")).FullName;
        string outside = Directory.CreateDirectory(Path.Combine(area, "outside")).FullName;
        string escape = Path.Combine(docs, "shortcut"), childPath = Path.Combine(sub, "child.txt");
        string[] denied = { "../../outside/private.txt", "../shortcut/private.txt", "unlisted.txt" };
        const string href = "../sub/child.txt"; // A sibling subtree, still inside the same junction root.
        string body = "[child](" + href + ")\n[up](" + denied[0] + ")\n[shortcut](" + denied[1] + ")";
        File.WriteAllText(Path.Combine(guide, "index.md"), body);
        File.WriteAllText(childPath, "authorized child");
        File.WriteAllText(Path.Combine(guide, "unlisted.txt"), "not referenced");
        File.WriteAllText(Path.Combine(outside, "private.txt"), "outside");
        CreateJunction(alias, docs);
        try
        {
            CreateJunction(escape, outside);
            using (var parent = PreviewRequest.Stage(Path.Combine(alias, "guide", "index.md"), root, sessionParts: true))
            {
                var opening = ReadSessionFile(parent, "request.previewreq");
                Require(Object.Equals(opening["childWindow"], "markdown") && Object.Equals(opening["body"], body),
                    "linked Markdown advertises child previews for its staged projection");
                var command = new Dictionary<string, object> { { "revision", 1 }, { "href", href } };
                using (var child = parent.StageChildWindow(command, () => true))
                {
                    Require(child != null && child.ForceNewWindow, "a relative link inside the verified root stages a child");
                    var data = ReadSessionFile(child, "request.previewreq");
                    Require(Object.Equals(data["body"], "authorized child") && !data.ContainsKey("editable") &&
                        !data.ContainsKey("saveMode"), "a linked child grants content but not editing");
                    WriteSessionFile(child, "ready", "");
                    WriteSessionFile(child, "save.json", "{\"revision\":1,\"body\":\"forged write\"}");
                    child.CheckSave();
                    Require(!child.Has("save-result.json") && File.ReadAllText(childPath) == "authorized child",
                        "a forged child save cannot modify the resolved file");
                }
                foreach (string bad in denied)
                {
                    command["href"] = bad;
                    // The broker treats a denied open and a null candidate as a failed child request.
                    PreviewRequest rejected = null;
                    try { rejected = parent.StageChildWindow(command, () => true); }
                    catch (IOException) { }
                    catch (UnauthorizedAccessException) { }
                    using (rejected) Require(rejected == null, "no linked child for " + bad);
                }
            }
        }
        finally
        {
            if (Directory.Exists(escape)) Directory.Delete(escape);
            Directory.Delete(alias);
        }
    }

    private static void CheckExplorerSelection(string fixture, string root, string worker)
    {
        string folder = Directory.CreateDirectory(Path.Combine(fixture, "selected-files")).FullName;
        string a = Path.Combine(folder, "item1.txt"), b = Path.Combine(folder, "item2.txt"),
            c = Path.Combine(folder, "item3.txt"), unrelated = Path.Combine(folder, "item4.txt");
        foreach (string path in new[] { a, b, c, unrelated }) File.WriteAllText(path, Path.GetFileName(path));
        var paths = new[] { c, b, a };
        var selected = ShellPreviewSelection.Create(paths, b);
        Require(selected != null && selected.Current == b && selected.IndexOf(b) == 1 &&
            selected.SameAs(ShellPreviewSelection.Create(paths, b)), "the selected focused item is the start, not the first row");
        Require(!selected.SameAs(ShellPreviewSelection.Create(paths, a)) &&
            !selected.SameAs(ShellPreviewSelection.Create(new[] { a, b, c }, b)) &&
            !selected.SameAs(ShellPreviewSelection.Create(new[] { c, b, unrelated }, b)),
            "a change in focus, order, or membership invalidates the captured selection");
        Require(ShellPreviewSelection.Create(paths, unrelated).Current == c &&
            ShellPreviewSelection.Create(new[] { a, a }, a) == null &&
            ShellPreviewSelection.Create(new[] { a, @"\\server\share\b.txt" }, a) == null &&
            ShellPreviewSelection.Create(new string[ShellPreviewSelection.Limit + 1], null) == null,
            "unselected focus falls back to the first row; duplicates, nonlocal paths and oversized selections are rejected");

        paths[0] = unrelated; // Subsequent mutations cannot change the captured order.
        Require(PreviewRequest.Stage(unrelated, root, explorerSelection: selected) == null,
            "unselected paths cannot be staged for the selection");
        using (var start = PreviewRequest.Stage(selected.Current, root, explorerSelection: selected))
        {
            var payload = ReadSessionFile(start, "request.previewreq");
            var position = (Dictionary<string, object>)payload["explorerSelection"];
            Require(Directory.GetDirectories(root).Count(dir => File.Exists(Path.Combine(dir, "request.previewreq"))) == 1 &&
                (int)position["position"] == 2 &&
                (int)position["count"] == 3 && !position.ContainsKey("paths"), "only the focused file is staged; no source paths are sent");
            WriteSessionFile(start, "ready", "");
            const string next = "{\"revision\":1,\"direction\":\"next\"}";
            const string previous = "{\"revision\":1,\"direction\":\"previous\"}";
            using (var last = AcceptReplacement(start, worker, OfferReplacement(start, worker, "navigate", next, "ok")))
            {
                Require(last.Original == a, "next follows the captured order, not natural sort");
                using (var first = AcceptReplacement(last, worker, OfferReplacement(last, worker, "navigate", next, "ok")))
                {
                    Require(first.Original == c && first.ExplorerSelection == selected, "next wraps only within the snapshot");
                    var incoming = OfferReplacement(first, worker, "navigate", previous, "ok");
                    string rejected = Path.Combine(root, incoming);
                    File.WriteAllText(Path.Combine(rejected, "blocked"), "");
                    Require(first.CheckReplacement(worker, () => {}, () => true) == null && !Directory.Exists(rejected) &&
                        first.Original == c && File.Exists(first.RequestPath), "a draft veto leaves the old preview and removes the candidate");
                    File.Delete(a);
                    using (var skipped = AcceptReplacement(first, worker, OfferReplacement(first, worker, "navigate",
                        "{\"revision\":2,\"direction\":\"previous\"}", "ok", steps: 2)))
                    {
                        Require(skipped.Original == b, "a vanished row is skipped within the captured selection");
                        File.Delete(c);
                        Require(OfferReplacement(skipped, worker, "navigate", previous, "failed") == null &&
                            !skipped.AwaitingReplacement && (string)ReadSessionFile(skipped, "request.previewreq")["body"] == "item2.txt",
                            "when no other selection is usable the existing snapshot stays active");
                        File.WriteAllText(a, "restored");
                        using (var back = AcceptReplacement(skipped, worker, OfferReplacement(skipped, worker, "navigate",
                            "{\"revision\":2,\"direction\":\"previous\"}", "ok", steps: 2)))
                            Require(back.Original == a, "previous wraps and can retry after failure");
                    }
                }
            }
        }
    }

    private static void CheckLinkedNavigation(string fixture, string root, string worker)
    {
        string target = Directory.CreateDirectory(Path.Combine(fixture, "navigation-target")).FullName;
        string alias = Path.Combine(fixture, "navigation-alias");
        string folder = Directory.CreateDirectory(Path.Combine(target, "rows")).FullName;
        string rows = Path.Combine(alias, "rows"), first = Path.Combine(rows, "item1.txt"),
            middle = Path.Combine(rows, "item2.txt"), last = Path.Combine(rows, "item10-文档.txt");
        string dir = Path.Combine(rows, "item4"), missing = Path.Combine(rows, "vanishes.txt");
        string leaf = Path.Combine(folder, "item3.txt");
        CreateJunction(alias, target);
        try
        {
            Directory.CreateDirectory(dir);
            foreach (var file in new[] { first, middle, last, missing }) File.WriteAllText(file, Path.GetFileName(file));
            var paths = new List<string> { dir, missing };
            if (CreateSymbolicLink(leaf, Path.Combine(folder, "item2.txt"), 2) ||
                CreateSymbolicLink(leaf, Path.Combine(folder, "item2.txt"), 0))
                paths.Add(Path.Combine(rows, "item3.txt"));
            else Console.WriteLine("File symlink unavailable; skipping only the reparse leaf in linked navigation.");
            paths.Add(last);
            paths.Add(first);

            const string next = "{\"revision\":1,\"direction\":\"next\"}", previous = "{\"revision\":1,\"direction\":\"previous\"}";
            var selected = ShellPreviewSelection.Create(paths.ToArray(), first);
            using (var start = PreviewRequest.Stage(first, root, explorerSelection: selected))
            {
                File.Delete(missing); // Disappears after capture, not before selection validation.
                WriteSessionFile(start, "ready", "");
                int distance = paths.Count - 1;
                using (var forward = AcceptReplacement(start, worker, OfferReplacement(start, worker, "navigate", next, "ok", distance)))
                {
                    RequireLinkedNeighbor(forward, last);
                    var position = (Dictionary<string, object>)ReadSessionFile(forward, "request.previewreq")["explorerSelection"];
                    Require(Object.Equals(position["position"], paths.Count - 1) && Object.Equals(position["count"], paths.Count),
                        "skipped selection rows retain their original positions");
                    using (var back = AcceptReplacement(forward, worker, OfferReplacement(forward, worker, "navigate", previous, "ok", distance)))
                    {
                        RequireLinkedNeighbor(back, first);
                        File.Delete(last);
                        Require(OfferReplacement(back, worker, "navigate", next, "failed") == null && !back.AwaitingReplacement &&
                            File.Exists(back.RequestPath), "no fallback to the current file or an unselected neighbor");
                    }
                }
            }

            File.WriteAllText(last, Path.GetFileName(last));
            string cli = Path.Combine(Path.GetDirectoryName(worker), "FlashPeek.exe"), json;
            if (File.Exists(cli))
            {
                using (var process = Process.Start(new ProcessStartInfo(cli, "--neighbors \"" + middle + "\"") {
                    UseShellExecute = false, CreateNoWindow = true, RedirectStandardOutput = true, RedirectStandardError = true
                }))
                {
                    var stdout = process.StandardOutput.ReadToEndAsync();
                    var stderr = process.StandardError.ReadToEndAsync();
                    Require(process.WaitForExit(5000) && process.ExitCode == 0 && stdout.Wait(1000) &&
                        stderr.Wait(1000) && stderr.Result.Length == 0, "the native CLI launcher returns linked neighbors over stdout");
                    json = stdout.Result;
                }
            }
            else // The focused media-only build has no launcher.
                json = new JavaScriptSerializer().Serialize(PreviewRequest.Neighbors(PreviewCli.LocalPath(middle)));
            var neighbors = new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(json);
            Require(Object.Equals(neighbors["previous"], first) && Object.Equals(neighbors["next"], last),
                "--neighbors returns natural-order alias paths, not resolved paths or a reparse leaf");
            foreach (string direction in new[] { "previous", "next" })
            using (var single = PreviewRequest.Stage(middle, root))
            {
                WriteSessionFile(single, "ready", "");
                using (var neighbor = AcceptReplacement(single, worker, OfferReplacement(single, worker, "navigate",
                    direction == "previous" ? previous : next, "ok")))
                {
                    RequireLinkedNeighbor(neighbor, (string)neighbors[direction]);
                    Require(OfferReplacement(neighbor, worker, "navigate", direction == "previous" ? previous : next,
                        "unavailable") == null, "single-file navigation skips directories and never wraps");
                }
            }
        }
        finally
        {
            if (File.Exists(leaf)) File.Delete(leaf);
            Directory.Delete(alias);
        }
    }

    private static void RequireLinkedNeighbor(PreviewRequest request, string alias)
    {
        var payload = ReadSessionFile(request, "request.previewreq");
        Require(request.Original == alias && Object.Equals(payload["body"], Path.GetFileName(alias)) &&
            Object.Equals(payload["readOnlyReason"], "directory-link") && !payload.ContainsKey("editable") &&
            !payload.ContainsKey("saveMode"), "linked navigation stages the expected alias without granting writes");
    }

    private const string ArchiveMailbox = "part-archive-page";

    private static void SendArchivePage(PreviewRequest request, int revision, int index, Func<bool> current, string id = null)
    {
        string session = id ?? Path.GetFileName(Path.GetDirectoryName(request.RequestPath));
        WriteSessionFile(request, ArchiveMailbox + ".json", new JavaScriptSerializer().Serialize(
            new { session, generation = 1, operation = "archive-page", revision, index }));
        request.CheckContentActions(current);
    }

    private static Dictionary<string, object> WaitArchivePage(PreviewRequest request, int revision)
    {
        string name = ArchiveMailbox + "-result.json";
        Dictionary<string, object> reply = null;
        Require(SpinWait.SpinUntil(() => {
            try { reply = ReadSessionFile(request, name); return Object.Equals(reply["revision"], revision); }
            catch (IOException) { return false; }
        }, 4000), "archive page reply " + revision);
        return reply;
    }

    private static void CheckLargeArchivePaging(string fixture, string root)
    {
        string file = Path.Combine(fixture, "large-catalog.zip");
        using (var zip = new ZipArchive(File.Create(file), ZipArchiveMode.Create))
            for (int n = 0; n < 1002; ++n)
                using (var stream = zip.CreateEntry(n == 500 ? "../never-extract.txt" : "member-" + n + ".txt").Open())
                    stream.WriteByte((byte)(n % 256));
        using (var request = PreviewRequest.Stage(file, root))
            Require(!ReadSessionFile(request, "request.previewreq").ContainsKey("sessionParts"), "legacy archive retains its 500-row snapshot");
        using (var request = PreviewRequest.Stage(file, root, sessionParts: true))
        {
            var info = ReadSessionFile(request, "request.previewreq");
            var overview = (Dictionary<string, object>)info["overview"];
            var slot = Path.GetDirectoryName(request.RequestPath);
            var offer = (Dictionary<string, object>)info["sessionParts"];
            Require((string)offer["kind"] == "archive" && (string)offer["session"] == Path.GetFileName(slot) &&
                (int)overview["total"] == 1002 && ((ArrayList)overview["entries"]).Count == 500 &&
                (bool)overview["listLimited"] && Directory.GetFiles(slot).Length == 1,
                "large ZIP publishes only the 500-entry first screen; no eager page files or extraction");
            Require((string)ExtractEntry(request, 1, 501)["status"] == "invalid", "unpublished ordinal cannot extract");
            SendArchivePage(request, 99, 2, () => true, Guid.NewGuid().ToString());
            SendArchivePage(request, 1, 1, () => true);
            Require((string)WaitArchivePage(request, 1)["status"] == "failed", "no page-one replay");
            SendArchivePage(request, 2, 2, () => true);
            var body = (Dictionary<string, object>)WaitArchivePage(request, 2)["value"];
            var items = ((ArrayList)body["entries"]).Cast<Dictionary<string, object>>().ToArray();
            Require(items.Length == 500 && (bool)body["more"] && !(bool)items[0]["extractable"] &&
                (string)items[1]["name"] == "member-501.txt" && (bool)items[1]["extractable"] &&
                Directory.GetFiles(slot, "archive-item-*").Length == 0, "second page preserves order and traversal guard, without extraction");
            Require((string)ExtractEntry(request, 2, 500)["status"] == "invalid", "published traversal row cannot extract");
            var picked = ExtractEntry(request, 3, 501);
            Require((string)picked["status"] == "ok" &&
                File.ReadAllBytes(Path.Combine(slot, (string)picked["asset"])).SequenceEqual(new byte[] { 501 % 256 }),
                "later-page extraction uses only the explicitly selected absolute ordinal");
            SendArchivePage(request, 3, 3, () => true);
            body = (Dictionary<string, object>)WaitArchivePage(request, 3)["value"];
            Require(((ArrayList)body["entries"]).Count == 2 && !(bool)body["more"], "short final page marks end");
            SendArchivePage(request, 4, 4, () => true);
            Require((string)WaitArchivePage(request, 4)["status"] == "failed", "page after EOF rejected");
            SendArchivePage(request, 5, 101, () => true);
            Require((string)WaitArchivePage(request, 5)["status"] == "failed", "archive page cap enforced");
            File.SetLastWriteTimeUtc(file, File.GetLastWriteTimeUtc(file).AddMinutes(1));
            SendArchivePage(request, 6, 2, () => true);
            Require((string)WaitArchivePage(request, 6)["status"] == "failed", "cached catalog cannot outlive the file snapshot");
        }
        foreach (string reason in new[] { "closed", "switched", "cancelled" })
        {
            string slot;
            using (var request = PreviewRequest.Stage(file, root, sessionParts: true))
            using (var entered = new ManualResetEvent(false))
            using (var resume = new ManualResetEvent(false))
            {
                slot = Path.GetDirectoryName(request.RequestPath);
                WriteSessionFile(request, "ready", "");
                int host = Thread.CurrentThread.ManagedThreadId, checks = 0, superseded = 0;
                SendArchivePage(request, 1, 2, () => {
                    if (Thread.CurrentThread.ManagedThreadId == host) return true;
                    if (Interlocked.Increment(ref checks) == 64) { entered.Set(); resume.WaitOne(4000); }
                    return Volatile.Read(ref superseded) == 0;
                });
                try
                {
                    Require(entered.WaitOne(4000), "archive index ran in the background");
                    if (reason == "closed") WriteSessionFile(request, "closed", "");
                    else if (reason == "switched") Volatile.Write(ref superseded, 1);
                    else SendArchivePage(request, 2, -1, () => true);
                    Thread.Sleep(20); // Ensure the worker's bounded live-marker poll is due.
                }
                finally { resume.Set(); }
                Require(SpinWait.SpinUntil(() => {
                    try { using (File.Open(file, FileMode.Open, FileAccess.ReadWrite, FileShare.None)) return true; }
                    catch (IOException) { return false; }
                }, 2000), "cancelled archive index closes its source");
                Require(checks < 80 && !request.Has(ArchiveMailbox + "-result.json") &&
                    Directory.GetFiles(slot, "archive-item-*").Length == 0, "index stopped early with no late page: " + reason);
                if (reason != "closed")
                {
                    SendArchivePage(request, 3, 2, () => true);
                    Require((string)WaitArchivePage(request, 3)["status"] == "ok", "fresh revision works after cancellation");
                }
            }
            Require(!Directory.Exists(slot), "archive page staging cleaned on close");
        }
        string limited = Path.Combine(fixture, "oversized-directory.zip");
        foreach (bool countCap in new[] { true, false })
        {
            // Only the EOCD is needed: the guards run before seeking or reading the directory.
            byte[] eocd = new byte[22];
            BitConverter.GetBytes(0x06054b50).CopyTo(eocd, 0);
            BitConverter.GetBytes((ushort)(countCap ? 50001 : 501)).CopyTo(eocd, 8);
            BitConverter.GetBytes((ushort)(countCap ? 50001 : 501)).CopyTo(eocd, 10);
            BitConverter.GetBytes(countCap ? 0 : 8 * 1024 * 1024 + 1).CopyTo(eocd, 12);
            File.WriteAllBytes(limited, eocd);
            using (var request = PreviewRequest.Stage(limited, root, sessionParts: true))
            {
                var payload = ReadSessionFile(request, "request.previewreq");
                RequireNotice(payload, "limit", "zip-limit");
                Require(!payload.ContainsKey("sessionParts"), "oversized catalog cannot negotiate pages");
            }
        }
        var split = File.ReadAllBytes(file);
        int directoryOffset = (int)BitConverter.ToUInt32(split, split.Length - 22 + 16);
        for (int n = 0; n < 500; ++n)
            directoryOffset += 46 + BitConverter.ToUInt16(split, directoryOffset + 28) +
                BitConverter.ToUInt16(split, directoryOffset + 30) + BitConverter.ToUInt16(split, directoryOffset + 32);
        split[directoryOffset + 34] = 1; // A member after page one claims a different disk.
        File.WriteAllBytes(limited, split);
        using (var request = PreviewRequest.Stage(limited, root, sessionParts: true))
            RequireNotice(ReadSessionFile(request, "request.previewreq"), "failed", "invalid-zip");

        if (File.Exists(Path.Combine(Environment.SystemDirectory, "tar.exe")))
        {
            string compressed = Path.Combine(fixture, "forward.tar.gz");
            using (var gzip = new GZipStream(File.Create(compressed), CompressionMode.Compress))
            {
                for (int n = 0; n < 1002; ++n)
                {
                    var header = new byte[512];
                    Action<int, string> field = (offset, value) => Encoding.ASCII.GetBytes(value).CopyTo(header, offset);
                    field(0, "forward-" + n + ".txt"); field(100, "0000644"); field(108, "0000000"); field(116, "0000000");
                    field(124, "00000000000"); field(136, "00000000000"); field(148, "        "); header[156] = (byte)'0';
                    field(257, "ustar\0" + "00");
                    field(148, Convert.ToString(header.Sum(b => (int)b), 8).PadLeft(6, '0') + "\0 ");
                    gzip.Write(header, 0, header.Length);
                }
                gzip.Write(new byte[1024], 0, 1024);
            }
            using (var request = PreviewRequest.Stage(compressed, root, sessionParts: true))
            {
                var info = ReadSessionFile(request, "request.previewreq");
                var overview = (Dictionary<string, object>)info["overview"];
                Require((int)overview["total"] == 501 && (bool)overview["truncated"] && !info.ContainsKey("archiveEntry"),
                    "compressed TAR stops at the first screen plus lookahead");
                var next = request.RequestArchivePage(2, () => true);
                var last = request.RequestArchivePage(3, () => true);
                Require(next.entries.Count == 500 && next.more && next.entries[0].name == "forward-500.txt" &&
                    last.entries.Count == 2 && !last.more && last.entries.TrueForAll(row => !row.extractable),
                    "streamed TAR grows one bounded prefix at a time and remains catalog-only at EOF");
            }
        }
    }

    private static void CheckArchiveEntries(string fixture, string root, string worker)
    {
        string archive = Path.Combine(fixture, "gbk.zip");
        using (var zip = new ZipArchive(File.Create(archive), ZipArchiveMode.Create, false, Encoding.GetEncoding(936)))
        {
            using (var content = new StreamWriter(zip.CreateEntry("资料/中文.txt").Open())) content.Write("selected text");
            using (var content = new StreamWriter(zip.CreateEntry("../outside.txt").Open())) content.Write("outside");
            using (var content = zip.CreateEntry("oversized.txt").Open())
            {
                var bytes = new byte[64 * 1024];
                for (int i = 0; i <= PreviewRequest.ArchiveEntryLimit / bytes.Length; i++) content.Write(bytes, 0, bytes.Length);
            }
            using (var content = zip.CreateEntry("long.txt").Open())
            {
                var bytes = Enumerable.Repeat((byte)'a', 600 * 1024).ToArray();
                content.Write(bytes, 0, bytes.Length);
            }
            using (var content = zip.CreateEntry("sample.png").Open())
            {
                // Probe only the header; image decoding belongs to the native viewer.
                var header = new byte[24] { 137,80,78,71,13,10,26,10,0,0,0,13,73,72,68,82,0,0,0,12,0,0,0,15 };
                content.Write(header, 0, header.Length);
                content.Write(new byte[65536], 0, 65536);
            }
        }
        using (var request = PreviewRequest.Stage(archive, root, worker))
        {
            var payload = ReadRequest(root);
            var overview = (Dictionary<string, object>)payload["overview"];
            var rows = (ArrayList)overview["entries"];
            Require((string)((Dictionary<string, object>)rows[0])["name"] == "资料/中文.txt", "ZIP entries without UTF-8 bit decode as GBK");
            Require((string)ExtractEntry(request, 1, 1)["status"] == "invalid" &&
                (string)ExtractEntry(request, 2, 2)["status"] == "invalid", "archive rejection of traversal and oversized entries");
            var reply = ExtractEntry(request, 3, 0);
            string dir = Path.GetDirectoryName(request.RequestPath);
            Require((string)reply["status"] == "ok" && (string)reply["name"] == "中文.txt" &&
                File.ReadAllText(Path.Combine(dir, (string)reply["asset"])) == "selected text", "ZIP extraction is bounded, ordinal and staged");
            var text = ExtractEntry(request, 4, 3);
            string textAsset = Path.Combine(dir, (string)text["asset"]);
            Require((int)text["prefixBytes"] == 160 * 1024 && new FileInfo(textAsset).Length == 600 * 1024 &&
                File.ReadAllBytes(textAsset + ".head").SequenceEqual(Enumerable.Repeat((byte)'a', 160 * 1024)),
                "long archive text exposes only its exact preview prefix and preserves the full verified asset");
            using (var pinned = new FileStream(textAsset, FileMode.Open, FileAccess.Read, FileShare.Read))
                Require((string)ExtractEntry(request, 5, 4)["status"] == "busy" && File.Exists(textAsset + ".head"),
                    "an asset still in use keeps its verified prefix when replacement is declined");
            var image = ExtractEntry(request, 6, 4);
            string imageAsset = Path.Combine(dir, (string)image["asset"]);
            Require((int)image["prefixBytes"] == 24 && File.ReadAllBytes(imageAsset + ".head").SequenceEqual(File.ReadAllBytes(imageAsset).Take(24)) &&
                !File.Exists(textAsset + ".head") && !File.Exists(textAsset), "raster dimensions use a bounded header; old prefix and asset are retired");
            File.SetLastWriteTimeUtc(archive, File.GetLastWriteTimeUtc(archive).AddMinutes(1));
            Require((string)ExtractEntry(request, 7, 0)["status"] == "failed", "reject archive extraction from a changed original");
        }

        string tar = Path.Combine(Environment.SystemDirectory, "tar.exe");
        if (File.Exists(tar))
        {
            File.WriteAllText(Path.Combine(fixture, "member.txt"), "tar member");
            foreach (string suffix in new[] { "tar", "tar.gz", "tgz", "tar.bz2", "tar.xz" })
            {
                string path = Path.Combine(fixture, "package." + suffix);
                using (var process = Process.Start(new ProcessStartInfo(tar, "-acf \"" + path + "\" -C \"" + fixture + "\" member.txt") {
                    UseShellExecute = false, CreateNoWindow = true
                }))
                {
                    Require(process.WaitForExit(5000) && process.ExitCode == 0, "system tar creates " + suffix);
                }
                using (var request = PreviewRequest.Stage(path, root, worker))
                {
                    var data = ReadRequest(root);
                    object format, entry, notice;
                    data.TryGetValue("notice", out notice);
                    Require(data.TryGetValue("archiveFormat", out format) && (string)format == suffix.Split('.').Last() &&
                        data.TryGetValue("archiveEntry", out entry) && Object.Equals(entry, true),
                        "read-only archive format " + suffix + "; notice=" + new JavaScriptSerializer().Serialize(notice) + "; fields=" + String.Join(",", data.Keys));
                    var reply = ExtractEntry(request, 1, 0);
                    Require((string)reply["status"] == "ok" &&
                        File.ReadAllText(Path.Combine(Path.GetDirectoryName(request.RequestPath), (string)reply["asset"])) == "tar member",
                        "stream-extract only selected member from " + suffix);
                }
            }
        }
        if (!File.Exists(Path.Combine(Environment.SystemDirectory, "archiveint.dll"))) return;
        string[] formats = { "gz", "bz2", "xz" };
        string[] encoded = { "H4sIAAi6C2sC/ysoSi3LTC1XKEosVyguKUpNzOXlAgDUvuLRFAAAAA==",
            "QlpoOTFBWSZTWea3ReEAAAXRgAASQAAiIl2AIAAiJozRpPQgGgBwmB5aNlf6iw0XckU4UJDmt0Xh",
            "/Td6WFoAAATm1rRGAgAhARYAAAB0L+WjAQATcHJldmlldyByYXcgc3RyZWFtDQoAZCxZJIa/e78AASwU+AptAx+2830BAAAAAARZWg==" };
        for (int i = 0; i < formats.Length; i++)
        {
            string path = Path.Combine(fixture, "raw.txt." + formats[i]);
            File.WriteAllBytes(path, Convert.FromBase64String(encoded[i]));
            using (var request = PreviewRequest.Stage(path, root, worker))
            {
                Require((string)ReadRequest(root)["archiveFormat"] == formats[i], "standalone compressed stream");
                var reply = ExtractEntry(request, 1, 0);
                Require((string)reply["status"] == "ok" &&
                    File.ReadAllText(Path.Combine(Path.GetDirectoryName(request.RequestPath), (string)reply["asset"])) == "preview raw stream\r\n",
                    "bounded standalone decompression: " + formats[i]);
            }
        }
    }

    private static void CheckCurrentPdfPage(string fixture, string root, string worker)
    {
        string path = Path.Combine(fixture, "pages.pdf");
        string prefix = String.Join("\n", Enumerable.Range(0, 200).Select(i => "(This first page is deliberately longer than 16000 code units. " +
            "Here is more text to ensure it is long enough. " + i + ") Tj T*"));
        const string page = "<< /Type /Page /Parent 2 0 R /MediaBox [0 0 720 2250] /Resources << /Font << /F1 9 0 R >> >> /Contents ";
        WritePdfObjects(path, new[] { "<< /Type /Catalog /Pages 2 0 R >>", "<< /Type /Pages /Count 3 /Kids [3 0 R 4 0 R 5 0 R] >>",
            page + "6 0 R >>", page + "7 0 R >>", page + "8 0 R >>", PdfStream("BT /F1 8 Tf 10 TL 16 2100 Td\n" + prefix + "\nET"),
            PdfStream(""), PdfStream("BT /F1 12 Tf 16 50 Td (The requested third page.) Tj ET"),
            "<< /Type /Font /Subtype /Type1 /BaseFont /Helvetica >>" });
        using (var request = PreviewRequest.Stage(path, root, worker))
        {
            Require((bool)ReadRequest(root)["pdfTextPage"], "page-text capability advertised independently of legacy text");
            string dir = Path.GetDirectoryName(request.RequestPath);
            File.WriteAllText(Path.Combine(dir, "ready"), "");
            File.WriteAllText(Path.Combine(dir, "pdf-text.json"), "{\"revision\":1,\"page\":3}");
            request.CheckPdfPage();
            var reply = WaitPdfText(dir, 1);
            Require((int)reply["page"] == 3 && (string)reply["status"] == "ok" &&
                ((string)reply["text"]).Trim() == "The requested third page.", "select a later page after a long and a blank page");
            File.WriteAllText(Path.Combine(dir, "pdf-text.json"), "{\"revision\":2,\"page\":2}");
            request.CheckPdfPage();
            reply = WaitPdfText(dir, 2);
            Require((int)reply["page"] == 2 && (string)reply["status"] == "empty", "blank PDF page remains empty");
        }
        Func<int[]> workers = () => {
            var processes = Process.GetProcessesByName(Path.GetFileNameWithoutExtension(worker));
            try { return processes.Select(p => p.Id).ToArray(); }
            finally { foreach (var process in processes) process.Dispose(); }
        };
        int lease;
        var prior = workers();
        using (var cache = new IsolatedDerivativeCache(Path.Combine(fixture, "pdf-cache")))
        using (var request = PreviewRequest.Stage(path, root, worker, cache: cache))
        {
            WriteSessionFile(request, "ready", "");
            WriteSessionFile(request, "pdf-page.json", "{\"revision\":1,\"page\":2}");
            request.CheckPdfPage();
            var second = ReadSessionFile(request, "pdf-page-result.json");
            Require(Object.Equals(second["status"], "ok"), "page two renders through the lease");
            lease = workers().Except(prior).Single();
            WriteSessionFile(request, "pdf-page.json", "{\"revision\":2,\"page\":3}");
            request.CheckPdfPage();
            var third = ReadSessionFile(request, "pdf-page-result.json");
            Require(Object.Equals(third["status"], "ok") && Object.Equals(third["page"], 3) &&
                workers().Except(prior).SequenceEqual(new[] { lease }), "distinct page miss reuses the same PDF worker");
        }
        Require(!workers().Contains(lease), "closing the document synchronously revokes its renderer");
        CheckPdfLeaseBom(path, Path.Combine(fixture, "pdf-lease-bom.tmp"), worker);
    }

    private static void CheckPdfLeaseBom(string source, string output, string worker)
    {
        foreach (bool repeated in new[] { false, true })
        using (var process = Process.Start(new ProcessStartInfo(worker, "pdf-lease \"" + source + "\" \"" + output + "\"")
        {
            UseShellExecute = false, CreateNoWindow = true, RedirectStandardInput = true,
            RedirectStandardOutput = true, RedirectStandardError = true,
            StandardOutputEncoding = Encoding.ASCII, StandardErrorEncoding = Encoding.ASCII
        }))
        {
            try
            {
                var input = process.StandardInput;
                var pipe = input.BaseStream;
                Action<string> send = command => {
                    var bytes = Encoding.UTF8.GetBytes(command);
                    pipe.Write(bytes, 0, bytes.Length);
                    pipe.Flush();
                };
                // Count the preamble Process.Start may already have written, so
                // this sends exactly one or two BOMs on any console code page.
                const string bom = "\uFEFF";
                string prefix = input.Encoding.GetPreamble().SequenceEqual(Encoding.UTF8.GetPreamble()) ? "" : bom;
                var errors = process.StandardError.ReadToEndAsync();
                send(prefix + (repeated ? bom : "") + "P2\n");
                if (!repeated)
                {
                    var reply = process.StandardOutput.ReadLineAsync();
                    Require(reply.Wait(5000) && reply.Result != null && File.Exists(output) &&
                        Object.Equals(new JavaScriptSerializer().Deserialize<Dictionary<string, object>>(reply.Result)["page"], 2),
                        "a single leading UTF-8 BOM renders page two");
                    File.Delete(output); // The second request must not fail on an existing file.
                    send(bom + "P3\n");
                }
                input.Close();
                var remaining = process.StandardOutput.ReadToEndAsync();
                Require(process.WaitForExit(6000) && process.ExitCode == 1 &&
                    remaining.Wait(1000) && remaining.Result.Length == 0 &&
                    errors.Wait(1000) && errors.Result.Trim() == "FlashPeekMedia error 80070057" && !File.Exists(output),
                    repeated ? "a second BOM in the first frame is rejected" : "a BOM in a later frame is rejected");
            }
            finally
            {
                if (!process.HasExited) { process.Kill(); process.WaitForExit(); }
                File.Delete(output);
            }
        }
    }
}
