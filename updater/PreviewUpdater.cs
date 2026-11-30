using System;
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Net;
using System.Runtime.InteropServices;
using System.Security.Cryptography;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;
using System.Web.Script.Serialization;

internal static class PreviewUpdater
{
    private const int JsonLimit = 128 * 1024;
    private const int InstallerLimit = 512 * 1024 * 1024;
    private const string InstallManifest = "install-manifest.json";
    private static readonly UTF8Encoding Utf8 = new UTF8Encoding(false, true);
    private static readonly Regex Sha256Pattern = new Regex(@"\A[0-9a-fA-F]{64}\z", RegexOptions.CultureInvariant);

    private sealed class Installation
    {
        public string mode { get; set; }
        public string version { get; set; }
        public string channel { get; set; }
        public string feedUrl { get; set; }
    }

    private sealed class Release
    {
        public string version { get; set; }
        public string installerUrl { get; set; }
        public string sha256 { get; set; }
        public string notes { get; set; }
    }

    private sealed class CheckState { public string lastCheckedUtc { get; set; } }

    public static int Main(string[] args)
    {
        return Run(args, AppDomain.CurrentDomain.BaseDirectory, Path.Combine(
            Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "dev.flashpeek.windows"),
            Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.LocalApplicationData), "FlashPeek"),
            Path.GetTempPath(), DateTime.UtcNow, Console.Out, Console.Error);
    }

    internal static int Run(string[] args, string folder, string appData, string localState, string temp, DateTime now, TextWriter output, TextWriter errors)
    {
        bool background = args.Length == 1 && args[0] == "--check-background";
        try
        {
            string action = args.Length > 0 ? args[0] : "";
            if (!background && action != "--check" && action != "--update")
                throw new ArgumentException("Usage: FlashPeekUpdater --check [--manifest <url-or-file>] | --update [--manifest <url-or-file>] [--dry-run] | --check-background");
            string manifest = null;
            bool dryRun = false;
            for (int i = 1; i < args.Length; i++)
            {
                if (args[i] == "--manifest" && manifest == null && i + 1 < args.Length && !args[i + 1].StartsWith("--", StringComparison.Ordinal))
                    manifest = args[++i];
                else if (args[i] == "--dry-run" && action == "--update" && !dryRun) dryRun = true;
                else throw new ArgumentException("Unexpected or incomplete option: " + args[i]);
            }

            InstallerCleanup.Sweep(temp, now);
            // No URI parsing, state writes or network activity before the installation guard.
            string marker = Path.Combine(folder, InstallManifest);
            if (!File.Exists(marker) || (File.GetAttributes(marker) & FileAttributes.ReparsePoint) != 0)
                return Portable(background, output);
            Installation installed;
            using (var file = File.OpenRead(marker)) installed = ReadJson<Installation>(file);
            if (installed == null || installed.mode != "installed") return Portable(background, output);
            var current = new SemVer(installed.version);
            if (String.IsNullOrWhiteSpace(installed.channel) || String.IsNullOrWhiteSpace(installed.feedUrl))
                throw new FormatException("Incomplete install-manifest.json.");
            if (background && !ReserveCheck(appData, now)) return 0;

            Uri source = Location(manifest ?? installed.feedUrl, null);
            Release release;
            using (var data = new MemoryStream())
            {
                Copy(source, data, JsonLimit);
                data.Position = 0;
                release = ReadJson<Release>(data);
            }
            if (release == null || String.IsNullOrWhiteSpace(release.installerUrl) || release.notes == null ||
                !Sha256Pattern.IsMatch(release.sha256 ?? "")) throw new FormatException("Incomplete release manifest or invalid SHA-256.");
            var installer = Location(release.installerUrl, source);
            bool newer = new SemVer(release.version).CompareTo(current) > 0;
            // CLI feed overrides and dry runs are not authoritative for the installed product.
            if (manifest == null && !dryRun) PublishPending(localState, installed, release, installer, now, newer);
            if (!newer)
            {
                if (!background) output.WriteLine("up to date: " + installed.version);
                return 0;
            }
            if (background) return 0; // Never install from the background check.
            output.WriteLine("update available: " + installed.version + " -> " + release.version);
            if (action == "--update")
            {
                DownloadAndVerify(installer, release.sha256, temp, dryRun ? (Action<string>)null :
                    file => StartInstaller(file, folder));
                output.WriteLine(dryRun ? "installer SHA-256 verified (dry run)" : "installer SHA-256 verified; installation started");
            }
            return 0;
        }
        catch (Exception error)
        {
            if (!(error is IOException || error is UnauthorizedAccessException || error is Win32Exception ||
                error is WebException || error is ArgumentException || error is FormatException ||
                error is InvalidOperationException || error is CryptographicException || error is NotSupportedException ||
                error is OverflowException || error is System.Security.SecurityException)) throw;
            if (background) return 0;
            errors.WriteLine("FlashPeekUpdater: " + error.Message);
            return error is ArgumentException ? 2 : 1;
        }
    }

    private static int Portable(bool background, TextWriter output)
    {
        if (!background) output.WriteLine("portable mode: auto-update disabled");
        return 0;
    }

    private static Uri Location(string value, Uri source)
    {
        if (String.IsNullOrWhiteSpace(value)) throw new FormatException("Missing update URL or file path.");
        Uri uri;
        if (!Uri.TryCreate(value, UriKind.Absolute, out uri))
            uri = source == null ? new Uri(Path.GetFullPath(value)) : new Uri(source, value);
        if (uri.Scheme == "https" && !String.IsNullOrEmpty(uri.Host) && String.IsNullOrEmpty(uri.UserInfo)) return uri;
        if (uri.IsFile && !uri.IsUnc && (source == null || source.IsFile)) return uri;
        throw new FormatException("Updates require HTTPS or a local file (no network shares or HTTPS-to-file redirects).");
    }

    private static void Copy(Uri uri, Stream target, long limit)
    {
        if (uri.IsFile)
        {
            using (var file = File.OpenRead(uri.LocalPath)) CopyStream(file, target, limit);
            return;
        }
        ServicePointManager.SecurityProtocol = SecurityProtocolType.Tls12;
        for (int redirects = 0; redirects <= 5; redirects++)
        {
            var request = (HttpWebRequest)WebRequest.Create(uri);
            request.AllowAutoRedirect = false;
            request.Timeout = 15000;
            request.ReadWriteTimeout = 15000;
            request.UserAgent = "FlashPeekUpdater";
            using (var response = (HttpWebResponse)request.GetResponse())
            {
                int status = (int)response.StatusCode;
                if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308)
                {
                    uri = Location(response.Headers[HttpResponseHeader.Location], uri);
                    continue;
                }
                if (status != 200 || response.ContentLength > limit) throw new IOException("Invalid update download response.");
                using (var stream = response.GetResponseStream()) CopyStream(stream, target, limit);
                return;
            }
        }
        throw new IOException("Too many update redirects.");
    }

    private static void CopyStream(Stream source, Stream target, long limit)
    {
        var buffer = new byte[65536];
        int count;
        while ((count = source.Read(buffer, 0, buffer.Length)) != 0)
        {
            limit -= count;
            if (limit < 0) throw new IOException("Update payload exceeds its size limit.");
            target.Write(buffer, 0, count);
        }
    }

    private static T ReadJson<T>(Stream stream)
    {
        using (var data = new MemoryStream())
        {
            CopyStream(stream, data, JsonLimit);
            string text = Utf8.GetString(data.ToArray()).TrimStart('\uFEFF');
            return new JavaScriptSerializer { MaxJsonLength = JsonLimit, RecursionLimit = 8 }.Deserialize<T>(text);
        }
    }

    [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
    private static extern bool MoveFileEx(string source, string destination, uint flags);

    private static void PublishPending(string directory, Installation installed, Release release, Uri installer, DateTime now, bool newer)
    {
        string state = Path.Combine(directory, "update-state.json");
        if (!newer)
        {
            if (Directory.Exists(directory)) File.Delete(state);
            return;
        }
        Directory.CreateDirectory(directory);
        string staging = Path.Combine(directory, "update-state-" + Guid.NewGuid().ToString("N") + ".tmp");
        try
        {
            using (var file = new FileStream(staging, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            using (var writer = new StreamWriter(file, Utf8))
                writer.Write(new JavaScriptSerializer().Serialize(new {
                    version = release.version, installerUrl = installer.AbsoluteUri,
                    checkedAtUtc = now.ToString("O", CultureInfo.InvariantCulture),
                    installedVersion = installed.version, channel = installed.channel, feedUrl = installed.feedUrl
                }));
            // Replace by rename so the tray and the frontend never observe partial JSON.
            if (!MoveFileEx(staging, state, 1 /* MOVEFILE_REPLACE_EXISTING */)) throw new Win32Exception();
        }
        finally { InstallerCleanup.TryDelete(staging); }
    }

    internal static bool ReserveCheck(string appData, DateTime now)
    {
        Directory.CreateDirectory(appData);
        string file = Path.Combine(appData, "update-check.json");
        // Exclusive access coordinates simultaneously started checks, including across login sessions.
        using (var state = new FileStream(file, FileMode.OpenOrCreate, FileAccess.ReadWrite, FileShare.None))
        {
            CheckState previous = null;
            try { if (state.Length > 0 && state.Length <= JsonLimit) previous = ReadJson<CheckState>(state); }
            catch (ArgumentException) { }
            catch (InvalidOperationException) { }
            DateTime checkedAt;
            if (previous != null && DateTime.TryParseExact(previous.lastCheckedUtc, "O", CultureInfo.InvariantCulture,
                DateTimeStyles.RoundtripKind, out checkedAt) && checkedAt <= now && now - checkedAt < TimeSpan.FromHours(24)) return false;
            byte[] record = Utf8.GetBytes(new JavaScriptSerializer().Serialize(new CheckState { lastCheckedUtc = now.ToString("O", CultureInfo.InvariantCulture) }));
            state.Position = 0;
            state.SetLength(0);
            state.Write(record, 0, record.Length);
            return true;
        }
    }

    private static void DownloadAndVerify(Uri uri, string expected, string temp, Action<string> install)
    {
        string file = Path.Combine(temp, "FlashPeek-Setup-" + Guid.NewGuid().ToString("N") + ".exe");
        bool created = false, started = false;
        try
        {
            using (var download = new FileStream(file, FileMode.CreateNew, FileAccess.Write, FileShare.None))
            {
                created = true;
                Copy(uri, download, InstallerLimit);
            }
            using (var read = File.Open(file, FileMode.Open, FileAccess.Read, FileShare.Read))
            using (var sha = SHA256.Create())
            {
                string actual = BitConverter.ToString(sha.ComputeHash(read)).Replace("-", "");
                if (!String.Equals(expected, actual, StringComparison.OrdinalIgnoreCase))
                    throw new CryptographicException("Installer SHA-256 mismatch; refusing to run it.");
                if (install != null) { install(file); started = true; }
            }
        }
        finally { if (created && !started) InstallerCleanup.TryDelete(file); }
    }

    private static void StartInstaller(string file, string folder)
    {
        string viewer = Path.Combine(folder, "FlashPeek.Runner.exe");
        var runners = Process.GetProcessesByName("FlashPeek.Runner");
        int session;
        using (var self = Process.GetCurrentProcess()) session = self.SessionId;
        try
        {
            foreach (var runner in runners)
            {
                try
                {
                    if (runner.SessionId == session && String.Equals(runner.MainModule.FileName, viewer, StringComparison.OrdinalIgnoreCase))
                        throw new IOException("Close the current preview before updating to avoid interrupting edits.");
                }
                catch (InvalidOperationException) { if (!runner.HasExited) throw; }
            }
        }
        finally { foreach (var runner in runners) runner.Dispose(); }
        string hotkey = Path.Combine(folder, "FlashPeekHotkey.exe");
        bool restart = RunHotkey(hotkey, "--status") == 0;
        string runValue = Microsoft.Win32.Registry.GetValue(@"HKEY_CURRENT_USER\Software\Microsoft\Windows\CurrentVersion\Run",
            "FlashPeekHotkey", null) as string;
        string tasks = String.Equals(runValue, "\"" + hotkey + "\"", StringComparison.OrdinalIgnoreCase) ? "hotkey" : "!hotkey";
        try
        {
            if (RunHotkey(hotkey, "--stop") != 0) throw new IOException("Could not stop FlashPeekHotkey gracefully.");
            // Do not wait: the installer must replace this updater executable.
            using (var setup = Process.Start(new ProcessStartInfo(file, "/SP- /VERYSILENT /SUPPRESSMSGBOXES /NORESTART /NOCLOSEAPPLICATIONS /MERGETASKS=" + tasks) {
                UseShellExecute = false, WorkingDirectory = folder
            })) InstallerCleanup.AfterSetup(setup.Id, file, restart ? hotkey : null);
        }
        catch
        {
            if (restart)
            {
                try { using (Process.Start(new ProcessStartInfo(hotkey) { UseShellExecute = false, CreateNoWindow = true })) { } }
                catch (Win32Exception) { }
            }
            throw;
        }
    }

    private static int RunHotkey(string executable, string argument)
    {
        using (var process = Process.Start(new ProcessStartInfo(executable, argument) { UseShellExecute = false, CreateNoWindow = true }))
            return process.WaitForExit(7000) ? process.ExitCode : 1;
    }
}
