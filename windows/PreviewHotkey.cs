using System;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using Microsoft.Win32;

internal sealed class PreviewHotkey
{
    private const int Space = 0x20, Escape = 0x1B, KeyDown = 0x0100, KeyUp = 0x0101, Quit = 0x0012;
    private const string Instance = @"Local\BetterCodexPreview.Hotkey";
    private const string StopEvent = Instance + ".Stop";
    private const string RunKey = @"Software\Microsoft\Windows\CurrentVersion\Run";
    private const string RunName = "PreviewHotkey";
    private static readonly int[] Modifiers = { 0x10, 0x11, 0x12, 0x5B, 0x5C }; // Shift, Ctrl, Alt, Win.

    private readonly string viewer;
    private readonly string mediaWorker;
    private readonly AutoResetEvent wake = new AutoResetEvent(false);
    private readonly Hook callback;
    private FileView capturedView;
    private int capturedScan, capturedKey, generation;
    private Input queued, pendingInput;
    private bool spaceHeld, escapeHeld;
    private IntPtr dismissView;

    private sealed class Input
    {
        internal readonly FileView View;
        internal readonly int Scan, Key, Generation;
        internal Input(FileView view, int scan, int key, int generation)
        { View = view; Scan = scan; Key = key; Generation = generation; }
    }

    private PreviewRequest pending, active;
    private long started, relaunchAt;
    private readonly Stopwatch clock = Stopwatch.StartNew();

    private PreviewHotkey(string viewer)
    {
        this.viewer = viewer;
        mediaWorker = Path.Combine(Path.GetDirectoryName(viewer), "PreviewMedia.exe");
        callback = OnKeyboard;
    }

    [STAThread]
    private static int Main(string[] args)
    {
        try
        {
            string exe = typeof(PreviewHotkey).Assembly.Location;
            string viewer = Path.Combine(Path.GetDirectoryName(exe), "BetterCodexPreview.exe");
            if (args.Length == 0) return File.Exists(viewer) ? new PreviewHotkey(viewer).Run() : 2;
            if (args.Length != 1) return 2;
            switch (args[0])
            {
                case "--status": return SignalListener(false) ? 0 : 1;
                case "--stop":
                    SignalListener(true);
                    return 0;
                case "--disable":
                    using (var key = Registry.CurrentUser.OpenSubKey(RunKey, true))
                        if (key != null) key.DeleteValue(RunName, false);
                    SignalListener(true);
                    return 0;
                case "--enable":
                    if (!File.Exists(viewer)) return 2;
                    if (!SignalListener(false))
                    {
                        using (Process.Start(new ProcessStartInfo(exe) { UseShellExecute = false })) { }
                        for (int i = 0; i < 40 && !SignalListener(false); i++) Thread.Sleep(50);
                        if (!SignalListener(false)) return 1;
                    }
                    using (var key = Registry.CurrentUser.CreateSubKey(RunKey))
                        key.SetValue(RunName, "\"" + exe + "\"", RegistryValueKind.String);
                    return 0;
                default: return 2;
            }
        }
        catch (Exception) { return 1; }
    }

    private static bool SignalListener(bool stop)
    {
        EventWaitHandle signal;
        if (!EventWaitHandle.TryOpenExisting(StopEvent, out signal)) return false;
        using (signal) return !stop || signal.Set();
    }

    private int Run()
    {
        bool owns;
        using (var instance = new Mutex(true, Instance, out owns))
        {
            if (!owns) return 0;
            var worker = new Thread(Work) { IsBackground = true, Name = "Preview Shell requests" };
            worker.SetApartmentState(ApartmentState.STA);
            Message message;
            PeekMessage(out message, IntPtr.Zero, 0, 0, 0); // Create the queue before exposing StopEvent.
            uint thread = GetCurrentThreadId();
            IntPtr hook = SetWindowsHookEx(13, callback, GetModuleHandle(null), 0); // WH_KEYBOARD_LL
            if (hook == IntPtr.Zero) return 1;
            try
            {
                worker.Start();
                using (var stop = new EventWaitHandle(false, EventResetMode.ManualReset, StopEvent))
                {
                    var registration = ThreadPool.RegisterWaitForSingleObject(stop,
                        (ignored, timedOut) => PostThreadMessage(thread, Quit, IntPtr.Zero, IntPtr.Zero),
                        null, Timeout.Infinite, true);
                    try
                    {
                        int result;
                        while ((result = GetMessage(out message, IntPtr.Zero, 0, 0)) > 0)
                        {
                            TranslateMessage(ref message);
                            DispatchMessage(ref message);
                        }
                        return result < 0 ? 1 : 0;
                    }
                    finally { registration.Unregister(null); }
                }
            }
            finally
            {
                UnhookWindowsHookEx(hook);
                GC.KeepAlive(callback);
                instance.ReleaseMutex();
            }
        }
    }

    private IntPtr OnKeyboard(int code, IntPtr message, IntPtr data)
    {
        if (code != 0 || (Marshal.ReadInt32(data, 8) & 0x10) != 0)
            return CallNextHookEx(IntPtr.Zero, code, message, data); // Ignore injected input.

        int key = Marshal.ReadInt32(data);
        if (key != Space && key != Escape) return CallNextHookEx(IntPtr.Zero, code, message, data);
        int kind = message.ToInt32();
        if (kind == KeyDown || kind == 0x0104)
        {
            bool held = key == Space ? spaceHeld : escapeHeld;
            if (key == Space) spaceHeld = true;
            else escapeHeld = true;
            if (!held && capturedKey == 0)
            {
                // Only the scoped focus check belongs on the hook thread, never COM or disk I/O.
                if (!HasModifiers() &&
                    (Marshal.ReadInt32(data, 8) & 0x20) == 0 && FileView.TryCapture(out capturedView) &&
                    (key == Space || capturedView.View == Volatile.Read(ref dismissView)))
                {
                    capturedKey = key;
                    capturedScan = Marshal.ReadInt32(data, 4);
                }
            }
            if (capturedKey == key) return new IntPtr(1);
        }
        else if (kind == KeyUp || kind == 0x0105)
        {
            if (key == Space) spaceHeld = false;
            else escapeHeld = false;
            if (capturedKey == key)
            {
                capturedKey = 0;
                if (capturedView.StillFocused() && !HasModifiers())
                {
                    var next = new Input(capturedView, capturedScan, key, Interlocked.Increment(ref generation));
                    Interlocked.Exchange(ref queued, next);
                    wake.Set();
                }
                return new IntPtr(1);
            }
        }
        return CallNextHookEx(IntPtr.Zero, code, message, data);
    }

    private void Work()
    {
        try { PreviewRequest.Prune(); }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        while (true)
        {
            int wait = active != null || pending != null ? 500 : Timeout.Infinite;
            if (relaunchAt > 0) wait = (int)Math.Max(0, relaunchAt - clock.ElapsedMilliseconds);
            wake.WaitOne(wait);
            try
            {
                CheckReplies();
                var next = Interlocked.Exchange(ref queued, null);
                if (next != null) StartRequest(next);
            }
            catch (Exception error)
            {
                if (!Expected(error)) throw;
                if (pending != null) DropPending();
            }
        }
    }

    private bool Current(Input input) { return input.Generation == Volatile.Read(ref generation); }

    private void StartRequest(Input input)
    {
        FileView view = input.View;
        int key = input.Key;
        bool sent = false;
        PreviewRequest request = null;
        try
        {
            if (!Current(input) || !view.StillFocused()) return;
            string selected = ShellSelection.Read(view);
            if (!Current(input) || !view.StillFocused()) return;
            if (active != null && view.View == Volatile.Read(ref dismissView) &&
                String.Equals(selected, active.Original, StringComparison.OrdinalIgnoreCase) &&
                active.CanDismiss())
            {
                active.Launch(viewer, true, key == Space);
                sent = true;
                return;
            }
            if (key == Escape) return;
            request = PreviewRequest.Stage(selected, worker: mediaWorker, current: () => Current(input));
            if (request == null || !Current(input) || !view.StillFocused()) return;
            CheckReplies();
            if (!Current(input) || !view.StillFocused()) return;
            request.Watch(() => wake.Set());
            request.Launch(viewer);
            if (pending != null) DropPending();
            pending = request;
            pendingInput = input;
            started = clock.ElapsedMilliseconds;
            sent = true;
        }
        catch (Exception error)
        {
            if (!Expected(error)) throw;
        }
        finally
        {
            if (!sent)
            {
                if (request != null) request.Dispose();
                if (Current(input) && !HasModifiers() && view.StillFocused())
                {
                    // Restore the ordinary action only to the still-focused file view.
                    int detail = 1 | ((input.Scan & 0xFF) << 16);
                    PostMessage(view.Focus, KeyDown, new IntPtr(key), new IntPtr(detail));
                    PostMessage(view.Focus, KeyUp, new IntPtr(key), new IntPtr(unchecked((int)0xC0000000) | detail));
                }
            }
        }
    }

    private void CheckReplies()
    {
        if (active != null && (active.Has("open") || active.Has("closed") || active.Has("failed")))
        {
            var done = active;
            active = null;
            Volatile.Write(ref dismissView, IntPtr.Zero);
            using (done)
                if (done.Has("open")) ShellSelection.Locate(done.Original);
        }
        if (active != null) active.CheckSave();
        if (pending == null) return;
        if (pending.Has("ready"))
        {
            if (active != null) active.Dispose();
            active = pending;
            pending = null;
            Volatile.Write(ref dismissView, active.CanDismiss() ? pendingInput.View.View : IntPtr.Zero);
            pendingInput = null;
            relaunchAt = 0;
        }
        else if (pending.Has("failed") || pending.Has("blocked") || pending.Has("closed") ||
            clock.ElapsedMilliseconds - started > 10000)
        {
            DropPending();
        }
        else if (relaunchAt == 0 && pending.Has("recycle"))
        {
            // The marker is written just before process exit. Stay interruptible while waiting.
            relaunchAt = clock.ElapsedMilliseconds + 160;
            wake.Set();
        }
        else if (relaunchAt > 0 && clock.ElapsedMilliseconds >= relaunchAt)
        {
            relaunchAt = -1;
            if (Current(pendingInput) && pendingInput.View.StillFocused()) pending.Launch(viewer);
            else DropPending();
        }
    }

    private void DropPending()
    {
        pending.Dispose();
        pending = null;
        pendingInput = null;
        relaunchAt = 0;
    }

    private static bool Expected(Exception error)
    {
        return error is IOException || error is UnauthorizedAccessException || error is COMException ||
            error is Win32Exception || error is ArgumentException || error is InvalidOperationException ||
            error is InvalidCastException ||
            error is NotSupportedException;
    }

    private static bool HasModifiers()
    {
        foreach (int key in Modifiers)
            if (GetAsyncKeyState(key) < 0) return true;
        return false;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct Message
    {
        internal IntPtr Window;
        internal uint Id;
        internal IntPtr WParam, LParam;
        internal uint Time;
        internal int X, Y, Private;
    }

    private delegate IntPtr Hook(int code, IntPtr message, IntPtr data);
    [DllImport("kernel32.dll")] private static extern uint GetCurrentThreadId();
    [DllImport("kernel32.dll", CharSet = CharSet.Unicode)] private static extern IntPtr GetModuleHandle(string name);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr SetWindowsHookEx(int kind, Hook callback, IntPtr module, uint thread);
    [DllImport("user32.dll")] private static extern bool UnhookWindowsHookEx(IntPtr hook);
    [DllImport("user32.dll")] private static extern IntPtr CallNextHookEx(IntPtr hook, int code, IntPtr message, IntPtr data);
    [DllImport("user32.dll")] private static extern short GetAsyncKeyState(int key);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern bool PostMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern bool PostThreadMessage(uint thread, uint message, IntPtr wParam, IntPtr lParam);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern bool PeekMessage(out Message message, IntPtr window, uint first, uint last, uint flags);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern int GetMessage(out Message message, IntPtr window, uint first, uint last);
    [DllImport("user32.dll")] private static extern bool TranslateMessage(ref Message message);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern IntPtr DispatchMessage(ref Message message);
}
