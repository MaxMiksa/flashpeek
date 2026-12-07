using System;
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Text;
using System.Runtime.InteropServices;
using System.Threading;
using Microsoft.Win32.SafeHandles;

internal sealed partial class PreviewRequest
{
    // The native launcher writes the owned runner's PID before resuming it.
    // Preserve that binding across in-window navigation and reload.
    internal bool ForceNewWindow { get; set; }
    internal bool NestedWindow { get; private set; }
    internal uint IsolatedPid() { return Has("isolated") ? ReadRunnerMarker(directory, "isolated") : 0; }

    internal void ResetRecycleLaunch()
    {
        bool isolated = IsolatedPid() != 0;
        using (PreviewOverview.PinParents(directory))
        using (PreviewOverview.Pin(directory))
        {
            File.Delete(Path.Combine(directory, "recycle"));
            if (isolated)
            {
                File.Delete(Path.Combine(directory, "isolated"));
                File.Delete(Path.Combine(directory, "pinned"));
            }
        }
        if (isolated) ForceNewWindow = true;
    }

    private void InheritWindow(PreviewRequest old)
    {
        NestedWindow = old.NestedWindow;
        uint pid = old.IsolatedPid();
        if (pid != 0) File.WriteAllText(Path.Combine(directory, "isolated"), pid.ToString(CultureInfo.InvariantCulture), Encoding.ASCII);
        // The pin belongs to the window, not the staged file. The viewer may
        // subsequently remove this marker to unpin the replacement.
        pid = ReadRunnerMarker(old.directory, "pinned");
        if (pid != 0) File.WriteAllText(Path.Combine(directory, "pinned"), pid.ToString(CultureInfo.InvariantCulture), Encoding.ASCII);
    }

    private static uint ReadRunnerMarker(string folder, string name)
    {
        try
        {
            using (PreviewOverview.PinParents(folder))
            using (PreviewOverview.Pin(folder))
            using (var file = PreviewLinkedFile.OpenLocal(Path.Combine(folder, name), FileAccess.Read, FileShare.Read | FileShare.Delete))
            {
                PreviewEdit.Version version;
                if (!PreviewEdit.IsLocalHandle(file, Path.Combine(folder, name), out version) || file.Length < 1 || file.Length > 10) return 0;
                var bytes = new byte[11];
                int count = Read(file, bytes);
                uint pid;
                return count > 0 && count <= 10 && uint.TryParse(Encoding.ASCII.GetString(bytes, 0, count),
                    NumberStyles.None, CultureInfo.InvariantCulture, out pid) && pid <= Int32.MaxValue ? pid : 0;
            }
        }
        catch (IOException) { return 0; }
        catch (UnauthorizedAccessException) { return 0; }
        catch (Win32Exception) { return 0; }
    }

    internal static Process OpenRunner(string executable, uint pid)
    {
        if (pid == 0 || pid > Int32.MaxValue) return null;
        Process process = null;
        try
        {
            process = Process.GetProcessById((int)pid);
            if (process.HasExited || !String.Equals(process.MainModule.FileName, executable, StringComparison.OrdinalIgnoreCase)) return null;
            var result = process;
            process = null;
            return result;
        }
        catch (ArgumentException) { return null; }
        catch (InvalidOperationException) { return null; }
        catch (Win32Exception) { return null; }
        finally { if (process != null) process.Dispose(); }
    }

    internal bool IsPinned()
    {
        return Has("pinned") && IsLiveRunnerMarker(directory, "pinned",
            Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "FlashPeek.Runner.exe"));
    }

    private static bool IsLiveRunnerMarker(string folder, string name, string executable)
    {
        if (!File.Exists(Path.Combine(folder, name))) return false;
        using (var process = OpenRunner(executable, ReadRunnerMarker(folder, name)))
        {
            if (process == null) return false;
            try { return File.GetLastWriteTimeUtc(Path.Combine(folder, name)) >= process.StartTime.ToUniversalTime(); }
            catch (InvalidOperationException) { return false; }
            catch (Win32Exception) { return false; }
            catch (IOException) { return false; }
        }
    }

    internal static bool HasComparisonWindow(string executable, string roaming = null)
    {
        // NSH's normal single-instance launch can forward to an independent
        // window with the same app ID. In that situation, open a fresh runner
        // rather than allowing dispatch to choose the wrong window.
        foreach (bool cli in new[] { true, false })
        {
            try
            {
                var root = EnsureRoot(cli, roaming);
                foreach (var folder in Directory.EnumerateDirectories(root))
                {
                    Guid ignored;
                    if (!Guid.TryParseExact(Path.GetFileName(folder), "D", out ignored) ||
                        (File.GetAttributes(folder) & FileAttributes.ReparsePoint) != 0) continue;
                    // For pinned, honor only a presented, nonterminal snapshot.
                    // An isolated runner may still own NSH's mutex while closing.
                    if (IsLiveRunnerMarker(folder, "isolated", executable) ||
                        File.Exists(Path.Combine(folder, "presented")) &&
                        !File.Exists(Path.Combine(folder, "closed")) && !File.Exists(Path.Combine(folder, "cancelled")) &&
                        !File.Exists(Path.Combine(folder, "failed")) && !File.Exists(Path.Combine(folder, "open")) &&
                        !File.Exists(Path.Combine(folder, "locate")) && IsLiveRunnerMarker(folder, "pinned", executable))
                        return true;
                }
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
        return false;
    }
    internal uint TryDeliverWarm(string launcher, IntPtr source, Func<bool> current = null)
    {
        if (source == IntPtr.Zero || ForceNewWindow || NestedWindow || GetForegroundWindow() != source ||
            Environment.GetEnvironmentVariable("NSH_APP_DIR") != null) return 0;
        // The focus hook has a thread-affine message queue. Let it finish
        // presentation without blocking Explorer input or CLI request service.
        return VisibleRoute.TrySend(this, launcher, source, current);
    }

    private sealed class VisibleRoute
    {
        private const string Channel = "nsh.app.dev.flashpeek.windows.v2";
        private const string Ordinary = "FlashPeek.Launcher.OrdinaryReceiver.v1";
        private const string Deferred = "FlashPeek.Launcher.DeferredHints.v1";
        private const string Epoch = "FlashPeek.Launcher.LastDispatch.v3";
        private readonly PreviewRequest request;
        private readonly IntPtr source;
        private IntPtr receiver, window, hook;
        private uint pid;
        private bool entered, abandoned, hidden;
        private readonly WinEvent callback;
        private static int dispatchEpoch;

        private VisibleRoute(PreviewRequest request, IntPtr source)
        {
            this.request = request;
            this.source = source;
            callback = (h, e, hwnd, obj, child, thread, time) => Observe(hwnd);
        }

        internal static uint TrySend(PreviewRequest request, string launcher, IntPtr source, Func<bool> current)
        {
            var route = new VisibleRoute(request, source);
            // Cold, ambiguous, or not-yet-armed receivers stay with the launcher.
            if (!route.FindWindows()) return 0;
            var gate = new object();
            bool? sent = null;
            Action<bool> report = value => {
                lock (gate) if (!sent.HasValue) { sent = value; Monitor.Pulse(gate); }
            };
            var handoff = new Thread(() => {
                try { route.Deliver(launcher, report, current); }
                catch (Exception error) { if (!PreviewCli.Expected(error)) throw; }
                finally { report(false); }
            }) { IsBackground = true, Name = "FlashPeek foreground handoff" };
            lock (gate)
            {
                handoff.Start();
                while (!sent.HasValue) Monitor.Wait(gate);
                return sent.Value ? route.pid : 0;
            }
        }

        private bool FindWindows()
        {
            for (var hwnd = IntPtr.Zero; (hwnd = FindWindowEx(IntPtr.Zero, hwnd, "NshWindow", null)) != IntPtr.Zero;)
            {
                if (GetProp(hwnd, Channel) == IntPtr.Zero) continue;
                if (receiver != IntPtr.Zero || GetWindowThreadProcessId(hwnd, out pid) == 0 ||
                    !OwnsReceiver(hwnd) || GetProp(hwnd, Deferred) != IntPtr.Zero) return false;
                receiver = hwnd;
            }
            if (receiver == IntPtr.Zero) return false;
            for (var hwnd = IntPtr.Zero; (hwnd = FindWindowEx(IntPtr.Zero, hwnd, "NshWindow", null)) != IntPtr.Zero;)
            {
                if (!Owns(hwnd) || GetProp(hwnd, Channel) != IntPtr.Zero ||
                    (GetWindowLongPtr(hwnd, -16).ToInt64() & 0x40000000) != 0) continue;
                if (window != IntPtr.Zero) return false;
                window = hwnd;
            }
            if (window == IntPtr.Zero) return false;
            hidden = !IsWindowVisible(window);
            return IsOrdinaryWindow();
        }

        private bool Owns(IntPtr hwnd)
        {
            uint owner;
            return GetWindowThreadProcessId(hwnd, out owner) != 0 && owner == pid;
        }

        private bool OwnsReceiver(IntPtr hwnd)
        {
            return pid != 0 && Owns(hwnd) && !IsWindowVisible(hwnd) &&
                GetProp(hwnd, Channel) != IntPtr.Zero && GetProp(hwnd, Ordinary) == new IntPtr(pid);
        }

        private static bool Topmost(IntPtr hwnd)
        {
            SetLastError(0);
            long style = GetWindowLongPtr(hwnd, -20).ToInt64();
            return style == 0 && Marshal.GetLastWin32Error() != 0 || (style & 8) != 0;
        }

        private bool IsOrdinaryWindow()
        {
            return OwnsReceiver(receiver) && Owns(window) && IsWindowVisible(window) != hidden &&
                !IsIconic(window) && !IsHungAppWindow(window) && !Topmost(window);
        }

        private bool Alone()
        {
            for (var hwnd = IntPtr.Zero; (hwnd = FindWindowEx(IntPtr.Zero, hwnd, "NshWindow", null)) != IntPtr.Zero;)
                if (hwnd != receiver && GetProp(hwnd, Channel) != IntPtr.Zero) return false;
            return true;
        }

        private bool ResidentStandby(string root, string launcher, Process runner)
        {
            // A hidden ordinary HWND alone doesn't prove that its standby timer
            // won't expire. Only use an armed, published resident lease here.
            string marker = "resident-" + pid.ToString(CultureInfo.InvariantCulture);
            if (ReadRunnerMarker(root, marker) != pid ||
                File.GetLastWriteTimeUtc(Path.Combine(root, marker)) < runner.StartTime.ToUniversalTime()) return false;
            string executable = Path.Combine(Path.GetDirectoryName(launcher), "FlashPeekHotkey.exe");
            foreach (var name in new[] { "FlashPeek.Hotkey.Tray", "FlashPeek.Hotkey.Tray.Test" })
            {
                var tray = FindWindowEx(IntPtr.Zero, IntPtr.Zero, name, null);
                uint trayPid;
                if (tray == IntPtr.Zero || GetWindowThreadProcessId(tray, out trayPid) == 0 ||
                    GetProp(tray, "FlashPeek.InstantResident") != new IntPtr(trayPid)) continue;
                using (var process = OpenRunner(executable, trayPid)) if (process != null) return true;
            }
            return false;
        }

        private string MonitorHint()
        {
            var previous = SetThreadDpiAwarenessContext(new IntPtr(-4)); // Per-monitor v2
            if (previous == IntPtr.Zero) return null;
            try
            {
                var name = new StringBuilder(32);
                GetClassName(source, name, name.Capacity);
                var kind = name.ToString();
                Point cursor;
                var monitor = (kind == "Progman" || kind == "WorkerW") && GetPhysicalCursorPos(out cursor)
                    ? MonitorFromPoint(cursor, 2) : MonitorFromWindow(source, 2);
                var info = new MonitorInfo { Size = Marshal.SizeOf(typeof(MonitorInfo)) };
                return monitor != IntPtr.Zero && GetMonitorInfo(monitor, ref info)
                    ? String.Format(CultureInfo.InvariantCulture, "{{\"bounds\":[{0},{1},{2},{3}],\"workArea\":[{4},{5},{6},{7}]}}",
                        info.Bounds.Left, info.Bounds.Top, info.Bounds.Right, info.Bounds.Bottom,
                        info.Work.Left, info.Work.Top, info.Work.Right, info.Work.Bottom) : null;
            }
            finally { SetThreadDpiAwarenessContext(previous); }
        }

        private static bool Missing(string path, bool scope = false)
        {
            if (GetFileAttributes(path) != uint.MaxValue) return false;
            int error = Marshal.GetLastWin32Error();
            return error == 2 || scope && error == 3;
        }

        private static bool ScopeClear(string scope)
        {
            if (Missing(scope, true)) return true;
            using (PreviewOverview.Pin(scope))
                foreach (var folder in Directory.EnumerateDirectories(scope))
                {
                    Guid ignored;
                    if (!Guid.TryParseExact(Path.GetFileName(folder), "D", out ignored)) continue;
                    if ((File.GetAttributes(folder) & FileAttributes.ReparsePoint) != 0) return false;
                    foreach (var marker in new[] { "pinned", "pinned.tmp", "isolated", "recycle", "recycle.tmp" })
                        if (!Missing(Path.Combine(folder, marker))) return false;
                }
            return true;
        }

        private static bool RoutingClear(string root)
        {
            if (!ScopeClear(root)) return false;
            foreach (var lane in new[] { "cli", "windows" })
            {
                string legacy = Path.Combine(root, lane), v2 = Path.Combine(legacy, "v2");
                if (!ScopeClear(legacy) || !ScopeClear(v2) || !ScopeClear(Path.Combine(v2, "sessions"))) return false;
            }
            return true;
        }

        private bool IsStagedRequest()
        {
            using (var file = PreviewLinkedFile.OpenLocal(request.RequestPath, FileAccess.Read, FileShare.Read | FileShare.Delete))
            {
                PreviewEdit.Version version;
                return PreviewEdit.IsLocalHandle(file, request.RequestPath, out version) && version.Links == 1;
            }
        }

        private bool Fresh()
        {
            foreach (var marker in new[] { "presented", "ready", "isolated", "pinned", "pinned.tmp",
                "recycle", "recycle.tmp", "blocked", "closed", "cancelled", "failed", "open", "locate" })
                if (!Missing(Path.Combine(request.directory, marker))) return false;
            return true;
        }

        private void Deliver(string launcher, Action<bool> report, Func<bool> current)
        {
            var exe = Path.Combine(Path.GetDirectoryName(launcher), "FlashPeek.Runner.exe");
            string root = Path.Combine(Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData), "dev.flashpeek.windows", "requests");
            if (!request.directory.StartsWith(root + "\\", StringComparison.OrdinalIgnoreCase)) return;
            var path = Path.Combine(root, "route.lease");
            using (var process = OpenRunner(exe, pid))
            {
                if (process == null) return;
                hook = SetWinEventHook(3, 3, IntPtr.Zero, callback, 0, 0, 0); // EVENT_SYSTEM_FOREGROUND
                if (hook == IntPtr.Zero) return;
                try
                {
                    if (!Permits() || !PrimeWindow.Claim(window, pid)) return;
                    hidden = !IsWindowVisible(window);
                    if (!IsOrdinaryWindow()) return;
                    using (PreviewOverview.PinParents(request.directory))
                    using (PreviewOverview.Pin(request.directory))
                    using (var lease = CreateFile(path, 0xc0000000, 3, IntPtr.Zero, 4, 0x00200080, IntPtr.Zero))
                    {
                        PreviewEdit.Version info;
                        var range = new NativeOverlapped();
                        if (lease.IsInvalid || !GetFileInformationByHandle(lease, out info) || info.Links != 1 ||
                            (info.Attributes & (FileAttributes.ReparsePoint | FileAttributes.Directory)) != 0 ||
                            !LockFileEx(lease, 1, 0, 1, 0, ref range) || !RoutingClear(root) || !Fresh() ||
                            !IsStagedRequest() || hidden && !ResidentStandby(root, launcher, process)) return;
                        string monitor = hidden ? MonitorHint() : null;
                        if (hidden && monitor == null) return;
                        using (var changes = FindFirstChangeNotification(request.directory, false, 0x11))
                        {
                            // Opt into the same reveal handshake if visibility changes after
                            // dispatch. Delete-on-close releases any waiting renderer.
                            using (var offer = CreateFile(Path.Combine(request.directory, "focus-offer"),
                                0x10000, 7, IntPtr.Zero, 1, 0x04000100, IntPtr.Zero))
                            {
                                if (offer.IsInvalid || !Permits() || !IsOrdinaryWindow() || process.HasExited) return;
                                if (!AllowSetForegroundWindow(pid) && GetForegroundWindow() != window) return;
                                // Invalidate a resident replacement sampling this receiver.
                                // Use a unique epoch per send, even within the same host.
                                long epoch = ((long)GetCurrentProcessId() << 32) | (uint)Interlocked.Increment(ref dispatchEpoch);
                                if (!SetProp(receiver, Epoch, new IntPtr(epoch)) ||
                                    !Permits() || !IsOrdinaryWindow() || !Alone() || process.HasExited ||
                                    current != null && !current() || !SendRequest(receiver, request.RequestPath, monitor)) return;
                                report(true);
                                Present(process, offer, changes);
                            }
                        }
                    }
                }
                finally { UnhookWinEvent(hook); }
            }
        }

        private void Observe(IntPtr hwnd)
        {
            if (hwnd == IntPtr.Zero || !entered && hwnd == source || entered && hwnd == window) return;
            if (!entered && hwnd == window) entered = true;
            else abandoned = true;
        }

        private bool Permits()
        {
            Message msg;
            while (PeekMessage(out msg, IntPtr.Zero, 0, 0, 1)) DispatchMessage(ref msg);
            var foreground = GetForegroundWindow();
            Observe(foreground);
            return !abandoned && (entered ? foreground == window : foreground == source);
        }

        private bool Terminal()
        {
            return request.Has("cancelled") || request.Has("closed") || request.Has("blocked") ||
                request.Has("failed") || request.Has("recycle") || request.Has("open") || request.Has("locate");
        }

        private bool Eligible(Process process, bool includeHidden = false)
        {
            return Permits() && !Terminal() && !process.HasExited && Owns(window) &&
                (includeHidden || IsWindowVisible(window)) && !IsIconic(window) && !IsHungAppWindow(window);
        }

        private void Present(Process process, SafeFileHandle offer, ChangeHandle changes)
        {
            if (!PrimeWindow.Claim(window, pid)) return;
            var clock = Stopwatch.StartNew();
            bool revealed = false;
            while (clock.ElapsedMilliseconds < 10000 && Eligible(process, true))
            {
                bool presented = request.Has("presented");
                if (presented && IsWindowVisible(window))
                {
                    Focus(process, !revealed);
                    return;
                }
                if (!presented && !offer.IsClosed && request.Has("focus-ready") && ReadRunnerMarker(request.directory, "focus-ready") == pid)
                {
                    Focus(process, true);
                    offer.Dispose();
                    revealed = IsWindowVisible(window);
                }
                // Change notifications cover paint; the clock also handles a
                // marker arriving just before the native window becomes visible.
                uint count = changes.IsInvalid ? 0u : 1u;
                var signal = MsgWaitForMultipleObjectsEx(count, new[] { changes.DangerousGetHandle() }, 25, 0x04ff, 4);
                if (count != 0 && signal == 0 && !FindNextChangeNotification(changes)) changes.Dispose();
                if (changes.IsClosed) return;
            }
        }

        private void Focus(Process process, bool raise)
        {
            if (!Eligible(process, raise)) return;
            bool raised = raise && !Topmost(window) && SetWindowPos(window, new IntPtr(-1), 0, 0, 0, 0, 0x53);
            try
            {
                if (!Eligible(process)) return;
                AllowSetForegroundWindow(pid);
                if (GetForegroundWindow() != window && !Activate() && Eligible(process))
                {
                    var original = GetForegroundWindow();
                    WithInput(original, () => {
                        if (Eligible(process) && GetForegroundWindow() == original) Activate();
                    });
                }
                if (Eligible(process) && GetForegroundWindow() == window && !HasKeyboardFocus())
                    WithInput(window, () => {
                        if (Eligible(process) && GetForegroundWindow() == window && !HasKeyboardFocus()) SetFocus(window);
                    });
            }
            finally
            {
                if (raised && Owns(window)) SetWindowPos(window, new IntPtr(-2), 0, 0, 0, 0, 0x13);
            }
        }

        private bool Activate()
        {
            IntPtr ignored;
            return SetForegroundWindow(window) && SendMessageTimeout(window, 0, IntPtr.Zero, IntPtr.Zero, 3, 80, out ignored) != IntPtr.Zero &&
                GetForegroundWindow() == window;
        }

        private bool HasKeyboardFocus()
        {
            uint ignored;
            var info = new GuiInfo { Size = Marshal.SizeOf(typeof(GuiInfo)) };
            uint thread = GetWindowThreadProcessId(window, out ignored);
            return thread != 0 && GetGUIThreadInfo(thread, ref info) && GetAncestor(info.Focus, 2) == window;
        }

        private static void WithInput(IntPtr original, Action action)
        {
            var info = new GuiInfo { Size = Marshal.SizeOf(typeof(GuiInfo)) };
            if (original == IntPtr.Zero || IsHungAppWindow(original) || !GetGUIThreadInfo(0, ref info) ||
                (info.Flags & 0x1e) != 0 || info.Capture != IntPtr.Zero) return;
            foreach (int key in new[] { 1, 2, 4, 0x10, 0x11, 0x12, 0x5b, 0x5c })
                if (GetAsyncKeyState(key) < 0) return;
            uint ignored;
            uint input = GetWindowThreadProcessId(original, out ignored), caller = GetCurrentThreadId();
            if (input == 0 || input == caller || GetForegroundWindow() != original || !AttachThreadInput(caller, input, true)) return;
            try { action(); }
            finally { AttachThreadInput(caller, input, false); }
        }

        private static string Quoted(string value)
        {
            return "\"" + value.Replace("\\", "\\\\").Replace("\"", "\\\"") + "\"";
        }

        private static unsafe bool SendRequest(IntPtr receiver, string path, string monitor)
        {
            var bytes = Utf8.GetBytes("{\"args\":[" + Quoted(path) +
                (monitor == null ? "" : "," + Quoted(monitor)) + "],\"cwd\":\"\"}");
            fixed (byte* buffer = bytes)
            {
                var packet = new CopyData { Tag = new IntPtr(0x4e534849), Size = bytes.Length, Data = (IntPtr)buffer };
                IntPtr receipt;
                return SendMessageTimeout(receiver, 0x4a, IntPtr.Zero, (IntPtr)(&packet), 3, 150, out receipt) != IntPtr.Zero &&
                    receipt == new IntPtr(1);
            }
        }

        private sealed class ChangeHandle : SafeHandleMinusOneIsInvalid
        {
            public ChangeHandle() : base(true) { }
            protected override bool ReleaseHandle() { return FindCloseChangeNotification(handle); }
        }
        [StructLayout(LayoutKind.Sequential)] private struct Point { internal int X, Y; }
        [StructLayout(LayoutKind.Sequential)] private struct Rect { internal int Left, Top, Right, Bottom; }
        [StructLayout(LayoutKind.Sequential)] private struct MonitorInfo { internal int Size; internal Rect Bounds, Work; internal uint Flags; }
        [StructLayout(LayoutKind.Sequential)] private struct CopyData { internal IntPtr Tag; internal int Size; internal IntPtr Data; }
        [StructLayout(LayoutKind.Sequential)] private struct Message
        { internal IntPtr Window; internal uint Id; internal IntPtr W, L; internal int Time, X, Y, Private; }
        [StructLayout(LayoutKind.Sequential)] private struct GuiInfo
        { internal int Size, Flags; internal IntPtr Active, Focus, Capture, Menu, Move, Caret; internal int Left, Top, Right, Bottom; }
        private delegate void WinEvent(IntPtr hook, uint e, IntPtr hwnd, int obj, int child, uint thread, uint time);
        [DllImport("user32.dll")] private static extern IntPtr SetWinEventHook(uint min, uint max, IntPtr module, WinEvent call, uint pid, uint tid, uint flags);
        [DllImport("user32.dll")] private static extern bool UnhookWinEvent(IntPtr hook);
        [DllImport("user32.dll", EntryPoint = "PeekMessageW")] private static extern bool PeekMessage(out Message msg, IntPtr window, uint min, uint max, uint remove);
        [DllImport("user32.dll", EntryPoint = "DispatchMessageW")] private static extern IntPtr DispatchMessage(ref Message msg);
        [DllImport("user32.dll")] private static extern uint MsgWaitForMultipleObjectsEx(uint count, IntPtr[] handles, uint timeout, uint mask, uint flags);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
        private static extern SafeFileHandle CreateFile(string path, uint access, uint share, IntPtr security, uint mode, uint flags, IntPtr template);
        [DllImport("kernel32.dll", SetLastError = true)] private static extern bool GetFileInformationByHandle(SafeFileHandle file, out PreviewEdit.Version info);
        [DllImport("kernel32.dll")] private static extern bool LockFileEx(SafeFileHandle file, uint flags, uint reserved, uint low, uint high, ref NativeOverlapped range);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)] private static extern uint GetFileAttributes(string path);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] private static extern ChangeHandle FindFirstChangeNotification(string path, bool subtree, uint filter);
        [DllImport("kernel32.dll")] private static extern bool FindNextChangeNotification(ChangeHandle find);
        [DllImport("kernel32.dll")] private static extern bool FindCloseChangeNotification(IntPtr find);
        [DllImport("kernel32.dll")] private static extern void SetLastError(uint error);
        [DllImport("kernel32.dll")] private static extern uint GetCurrentThreadId();
        [DllImport("kernel32.dll")] private static extern uint GetCurrentProcessId();
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern IntPtr FindWindowEx(IntPtr parent, IntPtr after, string name, string text);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern IntPtr GetProp(IntPtr hwnd, string name);
        [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern bool SetProp(IntPtr hwnd, string name, IntPtr value);
        [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
        [DllImport("user32.dll")] private static extern bool IsWindowVisible(IntPtr hwnd);
        [DllImport("user32.dll")] private static extern bool IsIconic(IntPtr hwnd);
        [DllImport("user32.dll")] private static extern bool IsHungAppWindow(IntPtr hwnd);
        [DllImport("user32.dll", EntryPoint = "GetWindowLongPtrW", SetLastError = true)] private static extern IntPtr GetWindowLongPtr(IntPtr hwnd, int index);
        [DllImport("user32.dll")] private static extern bool AllowSetForegroundWindow(uint pid);
        [DllImport("user32.dll")] private static extern bool SetForegroundWindow(IntPtr hwnd);
        [DllImport("user32.dll")] private static extern bool SetWindowPos(IntPtr hwnd, IntPtr after, int x, int y, int width, int height, uint flags);
        [DllImport("user32.dll", EntryPoint = "SendMessageTimeoutW")]
        private static extern IntPtr SendMessageTimeout(IntPtr hwnd, uint msg, IntPtr w, IntPtr l, uint flags, uint timeout, out IntPtr result);
        [DllImport("user32.dll")] private static extern bool GetGUIThreadInfo(uint thread, ref GuiInfo info);
        [DllImport("user32.dll")] private static extern IntPtr GetAncestor(IntPtr hwnd, uint flag);
        [DllImport("user32.dll")] private static extern short GetAsyncKeyState(int key);
        [DllImport("user32.dll")] private static extern bool AttachThreadInput(uint caller, uint input, bool attach);
        [DllImport("user32.dll")] private static extern IntPtr SetFocus(IntPtr hwnd);
        [DllImport("user32.dll")] private static extern IntPtr SetThreadDpiAwarenessContext(IntPtr context);
        [DllImport("user32.dll", EntryPoint = "GetClassNameW", CharSet = CharSet.Unicode)]
        private static extern int GetClassName(IntPtr window, StringBuilder name, int length);
        [DllImport("user32.dll")] private static extern bool GetPhysicalCursorPos(out Point point);
        [DllImport("user32.dll")] private static extern IntPtr MonitorFromPoint(Point point, uint flags);
        [DllImport("user32.dll")] private static extern IntPtr MonitorFromWindow(IntPtr hwnd, uint flags);
        [DllImport("user32.dll", EntryPoint = "GetMonitorInfoW")] private static extern bool GetMonitorInfo(IntPtr monitor, ref MonitorInfo info);
    }

    [DllImport("user32.dll")] private static extern IntPtr GetForegroundWindow();
}
