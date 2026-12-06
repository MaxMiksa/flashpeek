using System;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using Microsoft.Win32.SafeHandles;

internal sealed class PreviewCli
{
    private const string RunnerChannel = "nsh.app.dev.flashpeek.windows.v2";
    internal string Target, Language, Command;
    internal bool ReadOnly, Wait, Neighbors, NewWindow;

    internal static PreviewCli Parse(string[] args, int start = 0)
    {
        var options = new PreviewCli();
        if (args.Length == start) { options.Command = "help"; return options; }
        if (args.Length == start + 1)
        {
            switch (args[start])
            {
                case "-h": case "--help": options.Command = "help"; return options;
                case "-v": case "--version": options.Command = "version"; return options;
                case "--close": options.Command = "close"; return options;
            }
        }
        for (int i = start; i < args.Length; i++)
        {
            string arg = args[i];
            switch (arg)
            {
                case "--read-only":
                    if (options.ReadOnly) throw new ArgumentException("Duplicate --read-only.");
                    options.ReadOnly = true; break;
                case "--wait":
                    if (options.Wait) throw new ArgumentException("Duplicate --wait.");
                    options.Wait = true; break;
                case "--neighbors":
                    if (options.Neighbors) throw new ArgumentException("Duplicate --neighbors.");
                    options.Neighbors = true; break;
                case "--new-window":
                    if (options.NewWindow) throw new ArgumentException("Duplicate --new-window.");
                    options.NewWindow = true; break;
                case "--lang":
                    if (options.Language != null || ++i >= args.Length || (args[i] != "zh" && args[i] != "en"))
                        throw new ArgumentException("Use --lang zh or --lang en once.");
                    options.Language = args[i]; break;
                case "--path":
                    if (++i >= args.Length || args[i].StartsWith("-", StringComparison.Ordinal))
                        throw new ArgumentException("--path requires a local file or folder path.");
                    SetPath(options, args[i]); break;
                case "--":
                    if (++i != args.Length - 1) throw new ArgumentException("Pass one file or folder path after --.");
                    SetPath(options, args[i]); break;
                default:
                    if (arg.StartsWith("-", StringComparison.Ordinal)) throw new ArgumentException("Unexpected option: " + arg);
                    SetPath(options, arg); break;
            }
        }
        if (options.Target == null) throw new ArgumentException("Specify a local file or folder. See flashpeek --help.");
        if (options.Neighbors && (options.ReadOnly || options.Wait || options.NewWindow || options.Language != null))
            throw new ArgumentException("Use --neighbors with a path only.");
        return options;
    }

    private static void SetPath(PreviewCli options, string path)
    {
        if (options.Target != null || String.IsNullOrWhiteSpace(path)) throw new ArgumentException("Specify exactly one path.");
        options.Target = path;
    }

    internal static string LocalPath(string path, string cwd = null)
    {
        path = path.Replace('/', '\\');
        int colon = path.IndexOf(':');
        if (path.StartsWith("\\\\", StringComparison.Ordinal) || colon >= 0 &&
            (colon != 1 || path.Length < 3 || path[2] != '\\' || path.IndexOf(':', 2) >= 0))
            throw new ArgumentException("Use a local file or folder (not a network path, device, or alternate stream).");
        // A resident request must resolve relative paths against the caller,
        // without changing the shared process's current directory.
        if (cwd != null && colon < 0)
            path = path.StartsWith("\\", StringComparison.Ordinal)
                ? Path.Combine(Path.GetPathRoot(cwd), path.TrimStart('\\'))
                : Path.Combine(cwd, path);
        path = Path.GetFullPath(path);
        if (!PreviewRequest.IsLocalPath(path)) throw new ArgumentException("Not a local file or folder: " + path);
        try
        {
            if ((File.GetAttributes(path) & FileAttributes.Device) != 0)
                throw new ArgumentException("Use a local file or folder, not a device.");
        }
        catch (FileNotFoundException) { throw; }
        catch (DirectoryNotFoundException) { throw; }
        catch (UnauthorizedAccessException) { } // Let the shared request path produce a status card.
        catch (IOException error)
        {
            int code = error.HResult & 0xffff;
            if (code == 2 || code == 3 || code == 123 || code == 161 || code == 267 || error is PathTooLongException) throw;
        }
        if (path.Length > 3) path = path.TrimEnd('\\');
        return path;
    }

    internal static int Run(string[] args, int start = 0, Reply reply = null, string cwd = null,
        bool newWindow = false, IntPtr source = default(IntPtr))
    {
        bool serving = false;
        Action<string> output = reply == null ? (Action<string>)Console.WriteLine : value => reply.Write(1, value);
        try
        {
            var options = Parse(args, start);
            switch (options.Command)
            {
                case "help":
                    output("Usage: flashpeek <file-or-folder> [--read-only] [--wait] [--new-window] [--lang zh|en]\n" +
                        "       flashpeek --close | --help | --version\n" +
                        "       flashpeek --neighbors <file-or-folder>  List adjacent previewable items as JSON\n" +
                        "  --read-only   Preview without writing to the file\n" +
                        "  --wait        Wait until this preview closes\n" +
                        "  --new-window  Open an independent comparison preview\n" +
                        "  --lang zh|en  Override the preview language\n" +
                        "  --close       Request normal closure of the current preview\n" +
                        "  -h, --help    Show this help\n" +
                        "  -v, --version Print the version");
                    return 0;
                case "version": output("FlashPeek " + PreviewBuild.Version); return 0;
                case "close": ClosePreview(); return 0;
            }
            options.Target = LocalPath(options.Target, cwd);
            if (options.Neighbors)
            {
                string json = new System.Web.Script.Serialization.JavaScriptSerializer().Serialize(PreviewRequest.Neighbors(options.Target));
                // The GUI broker has an output handle but no console code page
                // to set. ASCII JSON also survives the launcher's console relay.
                output(System.Text.RegularExpressions.Regex.Replace(json, @"[^\u0000-\u007f]",
                    match => "\\u" + ((int)match.Value[0]).ToString("x4")));
                return 0;
            }
            options.NewWindow |= newWindow || cwd == null && Environment.GetEnvironmentVariable("FLASHPEEK_CLI_NEW_WINDOW") == "1";
            serving = true;
            return options.Show(() => {
                if (reply != null) reply.Write(options.Wait ? 3 : 10);
            }, source);
        }
        catch (Exception error)
        {
            if (!Expected(error)) throw;
            if (reply == null) Console.Error.WriteLine("flashpeek: " + error.Message);
            else reply.Write(2, "flashpeek: " + error.Message);
            // Once parsed and validated, the old worker reported staging
            // errors to its parent as I/O errors, regardless of their type.
            return !serving && error is ArgumentException ? 2 : 1;
        }
    }

    // Only the launcher owns the caller's streams. The relay closes at the
    // terminal receipt; the same CLR process can continue owning the editor.
    internal sealed class Reply : IDisposable
    {
        private Stream stream;
        internal Reply(Stream stream) { this.stream = stream; }
        internal void Write(int kind, string message = null)
        {
            if (stream == null) return;
            try
            {
                if (message != null) message += "\r\n";
                int length = message == null ? 0 : Encoding.UTF8.GetByteCount(message);
                var frame = new byte[8 + length];
                frame[0] = (byte)kind;
                for (int i = 0; i < 4; i++) frame[4 + i] = (byte)(length >> (i * 8));
                if (length != 0) Encoding.UTF8.GetBytes(message, 0, message.Length, frame, 8);
                stream.Write(frame, 0, frame.Length);
                stream.Flush();
            }
            catch (IOException) { Dispose(); } // Ctrl+C must not cancel a live editor.
            finally { if (kind >= 10) Dispose(); }
        }
        public void Dispose()
        {
            var previous = stream;
            stream = null;
            if (previous != null) previous.Dispose();
        }
    }

    internal static int Relay(string[] args)
    {
        foreach (int id in new[] { -10, -11, -12 }) SetHandleInformation(GetStdHandle(id), 1, 0);
        using (var reply = new Reply(new FileStream(new SafeFileHandle(GetStdHandle(-11), true), FileAccess.Write)))
        {
            int result = Run(args, 2, reply, source: GetForegroundWindow());
            reply.Write(10 + result);
            return result;
        }
    }

    private int Show(Action opened, IntPtr source)
    {
        string folder = AppDomain.CurrentDomain.BaseDirectory;
        string viewer = Path.Combine(folder, "FlashPeek.exe");
        string worker = Path.Combine(folder, "FlashPeekMedia.exe");
        string root = PreviewRequest.EnsureRoot(cli: true);
        Process early = null;
        PreviewRequest request = null;
        try
        {
            request = PreviewRequest.Stage(Target, root, worker, readOnly: ReadOnly, language: Language, cliActions: true, sessionParts: true,
                begin: candidate => {
                    candidate.ForceNewWindow = NewWindow;
                    early = candidate.StartViewer(viewer);
                });
            if (request == null) throw new IOException("Could not stage the local file.");
            request.ForceNewWindow = NewWindow;
            return ServePrepared(ref request, ref early, viewer, worker, () => {
                opened();
                PreviewRequest.SchedulePrune(cli: true);
            }, source);
        }
        finally
        {
            if (early != null) early.Dispose();
            if (request != null)
            {
                try { request.Cancel(); }
                finally { request.Retire(); }
            }
        }
    }

    // Ownership follows the child viewer, never the parent request directory.
    // Pass the request by ref: reload/recycle may adopt a different snapshot.
    internal static int ServePrepared(ref PreviewRequest request, ref Process early, string viewer,
        string worker, Action opened, IntPtr source = default(IntPtr))
    {
        bool retried = false, fallback = false;
        bool announced = false;
        Action announce = () => {
            if (announced) return;
            opened();
            announced = true;
        };
        using (var changed = new AutoResetEvent(false))
        {
            for (;;)
            {
                Action wake = () => { try { changed.Set(); } catch (ObjectDisposedException) { } };
                request.Watch(wake);
                var launched = request;
                var firstLaunch = early;
                early = null;
                if (LaunchAndServe(ref request, viewer, worker, changed, wake, announce, firstLaunch, source)) return 0;
                if (launched != request) { retried = false; fallback = false; }
                if (!retried && request.Has("recycle"))
                {
                    var clock = Stopwatch.StartNew();
                    uint isolated = request.IsolatedPid();
                    using (var wait = new RecycleWait(isolated == 0 ? request.RecyclePid() : isolated, 0))
                    {
                        if (wait.ProcessExit != null) wait.ProcessExit.WaitOne(wait.Remaining(clock.ElapsedMilliseconds));
                        else Thread.Sleep(wait.Remaining(clock.ElapsedMilliseconds));
                        if (!wait.Exited(clock.ElapsedMilliseconds)) throw new IOException("FlashPeek did not restart in time.");
                    }
                    request.ResetRecycleLaunch();
                    retried = true;
                    continue;
                }
                if (!fallback && request.Has("failed") && request.HasImage)
                {
                    var notice = request.ImageFailure(() => true);
                    if (notice == null) throw new IOException("Could not prepare the preview.");
                    request.Retire();
                    request = notice;
                    fallback = true;
                    continue;
                }
                throw new IOException("FlashPeek could not display the request.");
            }
        }
    }

    private static bool LaunchAndServe(ref PreviewRequest request, string viewer, string worker,
        AutoResetEvent changed, Action wake, Action opened, Process firstLaunch, IntPtr source)
    {
        uint directPid = firstLaunch == null ? request.TryDeliverWarm(viewer, source) : 0;
        using (var launch = firstLaunch ?? (directPid != 0 ? null : request.StartViewer(viewer)))
        {
            var clock = Stopwatch.StartNew();
            bool ready = false;
            Process runner = null;
            try
            {
                for (;;)
                {
                    if (ready)
                    {
                        var recycled = request.TakeRecyclingReplacement(() => true);
                        if (recycled != null)
                        {
                            request.Retire();
                            request = recycled;
                            return false;
                        }
                    }
                    if (ready && runner != null && !runner.HasExited)
                    {
                        var next = request.CheckReplacement(worker, wake, () => !runner.HasExited, backgroundAuthority: 0);
                        if (next != null)
                        {
                            request.Retire();
                            request = next;
                        }
                    }
                    if (request.Has("closed") || request.Has("open") || request.Has("locate"))
                    {
                        if (request.Has("open") || request.Has("locate")) request.HandleFileAction();
                        if (!ready) opened();
                        return true;
                    }
                    if (request.Has("blocked")) throw new IOException("The current preview has unsaved changes or is closing.");
                    if (request.Has("failed") || (!ready && request.Has("recycle"))) return false;
                    if (!ready && request.Has("ready"))
                    {
                        ready = true;
                        IntPtr window;
                        string executable = Path.Combine(Path.GetDirectoryName(viewer), "FlashPeek.Runner.exe");
                        uint isolated = request.IsolatedPid();
                        uint owner = isolated != 0 ? isolated : directPid;
                        runner = owner != 0 ? PreviewRequest.OpenRunner(executable, owner) : FindRunner(executable, out window);
                        opened();
                    }
                    if (ready)
                    {
                        request.CheckSave();
                        request.CheckSourceChange();
                        if (runner == null || runner.HasExited) throw new IOException("The preview window's process exited unexpectedly.");
                        request.CheckContentActions(() => !runner.HasExited, new WaitHandle[] { changed });
                    }
                    else if (launch != null && launch.HasExited && launch.ExitCode != 0 || clock.ElapsedMilliseconds >= 10000)
                        throw new IOException("FlashPeek did not open the file.");
                    changed.WaitOne(1000);
                }
            }
            finally { if (runner != null) runner.Dispose(); }
        }
    }

    // Shell "open" can execute, rather than edit, script and executable formats.
    internal static bool CanOpenDefault(string ext)
    {
        return ext.Length != 0 && ext.IndexOf(' ') < 0 &&
            (" txt text md markdown rst adoc org log csv tsv json jsonc yaml yml toml ini xml sql css scss less " +
             "c h cpp hpp cs java go rs swift kt vue svelte ts tsx jsx html htm svg jpg jpeg png webp bmp gif ico " +
             "tif tiff heic heif avif pdf doc docx xls xlsx ppt pptx zip rar 7z tar gz tgz bz2 xz " +
             "mp3 wav m4a flac ogg aac wma mp4 m4v mov webm mkv ").Contains(" " + ext + " ");
    }

    private static void ClosePreview()
    {
        IntPtr window;
        string runnerPath = Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "FlashPeek.Runner.exe");
        using (var runner = FindRunner(runnerPath, out window))
            if (runner != null && !PostMessage(window, 0x0010, IntPtr.Zero, IntPtr.Zero)) // WM_CLOSE, not terminate
                throw new Win32Exception();
    }

    private static Process FindRunner(string executable, out IntPtr window)
    {
        window = IntPtr.Zero;
        for (var candidate = IntPtr.Zero; (candidate = FindWindowEx(IntPtr.Zero, candidate, "NshWindow", null)) != IntPtr.Zero;)
        {
            if (!IsWindowVisible(candidate) || GetProp(candidate, RunnerChannel) != IntPtr.Zero) continue;
            int pid;
            GetWindowThreadProcessId(candidate, out pid);
            if (pid == 0 || !HasReceiver(pid)) continue;
            Process process = null;
            try
            {
                process = Process.GetProcessById(pid);
                if (!String.Equals(process.ProcessName, "FlashPeek.Runner", StringComparison.OrdinalIgnoreCase) ||
                    (executable != null && !String.Equals(process.MainModule.FileName, executable, StringComparison.OrdinalIgnoreCase))) continue;
                window = candidate;
                var found = process;
                process = null;
                return found;
            }
            catch (ArgumentException) { }
            catch (InvalidOperationException) { }
            catch (Win32Exception) { }
            finally { if (process != null) process.Dispose(); }
        }
        return null;
    }

    private static bool HasReceiver(int pid)
    {
        // The NSH channel property is on a separate hidden window of the same process.
        for (var receiver = IntPtr.Zero; (receiver = FindWindowEx(IntPtr.Zero, receiver, "NshWindow", null)) != IntPtr.Zero;)
        {
            if (GetProp(receiver, RunnerChannel) == IntPtr.Zero) continue;
            int receiverPid;
            if (GetWindowThreadProcessId(receiver, out receiverPid) != 0 && receiverPid == pid) return true;
        }
        return false;
    }

    internal static bool Expected(Exception error)
    {
        return error is IOException || error is UnauthorizedAccessException || error is Win32Exception ||
            error is ArgumentException || error is InvalidOperationException || error is NotSupportedException || error is COMException;
    }

    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern IntPtr FindWindowEx(IntPtr parent, IntPtr after, string name, string text);
    [DllImport("user32.dll")] private static extern bool IsWindowVisible(IntPtr window);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern IntPtr GetProp(IntPtr window, string name);
    [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(IntPtr window, out int pid);
    [DllImport("user32.dll", SetLastError = true)] private static extern bool PostMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll")] private static extern IntPtr GetForegroundWindow();
    [DllImport("kernel32.dll")] private static extern IntPtr GetStdHandle(int id);
    [DllImport("kernel32.dll")] private static extern bool SetHandleInformation(IntPtr handle, uint mask, uint flags);
}
