using System;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Text.RegularExpressions;
using System.Threading;

internal static class PreviewLauncher
{
    private const string Dismiss = "--dismiss-preview=";
    private static readonly Regex Request = new Regex(
        @"\A(?:windows\\)?[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}\\request\.bcpreview\z",
        RegexOptions.CultureInvariant);
    private static readonly int[] Held = { 1, 2, 4, 0x10, 0x11, 0x12, 0x5B, 0x5C };

    internal static bool TryRequest(string root, string[] args, out string request, out bool dismiss)
    {
        request = null;
        dismiss = false;
        if (args.Length == 0 || args.Length > 2) return false;
        string arg = args[0].Replace('/', '\\');
        dismiss = arg.StartsWith(Dismiss, StringComparison.Ordinal);
        if (dismiss) arg = arg.Substring(Dismiss.Length);
        if (args.Length == 2 && (!dismiss || args[1] != "--space")) return false;
        if (!arg.StartsWith(root, StringComparison.OrdinalIgnoreCase) ||
            !Request.IsMatch(arg.Substring(root.Length))) return false;
        request = arg;
        return true;
    }

    private static int Main(string[] args)
    {
        try
        {
            string data = Environment.GetFolderPath(Environment.SpecialFolder.ApplicationData);
            string root = Path.Combine(data, @"dev.bettercodex.workspace-preview\requests") + "\\";
            string request;
            bool dismiss;
            if (!TryRequest(root, args, out request, out dismiss)) return 2;
            if (!File.Exists(request)) return 2;
            string folder = AppDomain.CurrentDomain.BaseDirectory;
            string runner = Path.Combine(folder, "BetterCodexPreview.Runner.exe");
            string requestFolder = Path.GetDirectoryName(request);
            bool activate = !dismiss && !File.Exists(Path.Combine(requestFolder, "presented"));
            bool retryAfterRecycle = File.Exists(Path.Combine(requestFolder, "recycle"));
            IntPtr source = GetForegroundWindow();
            var watch = Stopwatch.StartNew();
            string command = "\"" + (dismiss ? Dismiss : "") + request + "\"" +
                (args.Length == 2 ? " --space" : "");
            using (var child = Process.Start(new ProcessStartInfo(runner, command) {
                WorkingDirectory = folder, UseShellExecute = false
            }))
            {
                if (child == null) return 1;
                // The secondary runner already delegates to the NSH single instance.
                // An explicit close must never activate (or revive) a window.
                if (activate) Activate(runner, requestFolder, source, watch, retryAfterRecycle);
            }
            return 0;
        }
        catch (IOException) { return 1; }
        catch (UnauthorizedAccessException) { return 1; }
        catch (Win32Exception) { return 1; }
        catch (ArgumentException) { return 2; }
    }

    private static void Activate(string runner, string request, IntPtr source, Stopwatch watch, bool retryAfterRecycle)
    {
        bool triedSystem = false;
        while (watch.ElapsedMilliseconds < 1800)
        {
            IntPtr foreground = GetForegroundWindow();
            // If Windows or the user switched windows, never pull them back.
            if (foreground != source || Ended(request, retryAfterRecycle)) return;
            if (File.Exists(Path.Combine(request, "presented")))
            {
                IntPtr window = FindPreview(runner);
                if (window != IntPtr.Zero && window != foreground)
                {
                    if (GetForegroundWindow() != source || Ended(request, retryAfterRecycle) || !IsWindowVisible(window)) return;
                    if (!triedSystem)
                    {
                        triedSystem = true;
                        if (SetForegroundWindow(window)) return;
                    }
                    // Windows may deny a background launch from a controller. Only
                    // retry for this gesture, this same foreground and this window.
                    // The dummy key prevents a bare Alt tap opening the host's menu.
                    if (source != IntPtr.Zero && CanSignal(source))
                    {
                        var input = new[] { Key(0xA4, 0), Key(0xFF, 2), Key(0xA4, 2) };
                        int size = Marshal.SizeOf(typeof(Input));
                        uint sent = SendInput((uint)input.Length, input, size);
                        if (sent != input.Length)
                        {
                            // Never leave the modifier down after a partial insertion.
                            if (sent > 0) SendInput(1, new[] { input[2] }, size);
                            return;
                        }
                        for (int attempt = 0; attempt < 4 && GetForegroundWindow() == source &&
                            !Ended(request, retryAfterRecycle) && IsWindowVisible(window); attempt++)
                        {
                            if (SetForegroundWindow(window)) break;
                            Thread.Sleep(15);
                        }
                        return;
                    }
                }
                else if (window == foreground && window != IntPtr.Zero) return;
            }
            Thread.Sleep(20);
        }
    }

    private static bool Ended(string folder, bool retryAfterRecycle)
    {
        return File.Exists(Path.Combine(folder, "closed")) || File.Exists(Path.Combine(folder, "open")) ||
            File.Exists(Path.Combine(folder, "failed")) || File.Exists(Path.Combine(folder, "blocked")) ||
            (!retryAfterRecycle && File.Exists(Path.Combine(folder, "recycle")));
    }

    private static bool CanSignal(IntPtr source)
    {
        var info = new GuiThread { Size = Marshal.SizeOf(typeof(GuiThread)) };
        if (!GetGUIThreadInfo(0, ref info) || (info.Flags & 0x1E) != 0 || info.Capture != IntPtr.Zero) return false;
        foreach (int key in Held)
            if (GetAsyncKeyState(key) < 0) return false;
        return GetForegroundWindow() == source;
    }

    private static IntPtr FindPreview(string runner)
    {
        IntPtr found = IntPtr.Zero;
        var name = new StringBuilder(32);
        EnumWindows(delegate(IntPtr window, IntPtr _)
        {
            if (!IsWindowVisible(window) || GetClassName(window, name, name.Capacity) == 0 ||
                name.ToString() != "NshWindow") return true;
            uint id;
            GetWindowThreadProcessId(window, out id);
            if (id == 0) return true;
            try
            {
                using (var process = Process.GetProcessById((int)id))
                    if (!String.Equals(process.MainModule.FileName, runner, StringComparison.OrdinalIgnoreCase)) return true;
                found = window;
                return false;
            }
            catch (ArgumentException) { return true; }
            catch (InvalidOperationException) { return true; }
            catch (Win32Exception) { return true; }
        }, IntPtr.Zero);
        return found;
    }

    private static Input Key(ushort code, uint flags)
    {
        return new Input { Type = 1, Data = new InputData { Code = code, Flags = flags } };
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct GuiThread
    {
        internal int Size, Flags;
        internal IntPtr Active, Focus, Capture, MenuOwner, MoveSize, Caret;
        internal int Left, Top, Right, Bottom;
    }

    // The largest member of the Win64 INPUT union is MOUSEINPUT (32 bytes).
    [StructLayout(LayoutKind.Explicit, Size = 32)]
    private struct InputData
    {
        [FieldOffset(0)] internal ushort Code;
        [FieldOffset(4)] internal uint Flags;
        [FieldOffset(16)] internal IntPtr ExtraInfo;
    }

    [StructLayout(LayoutKind.Sequential)]
    private struct Input { internal uint Type; internal InputData Data; }
    private delegate bool EnumWindow(IntPtr window, IntPtr param);
    [DllImport("user32.dll")] private static extern IntPtr GetForegroundWindow();
    [DllImport("user32.dll")] private static extern bool SetForegroundWindow(IntPtr window);
    [DllImport("user32.dll")] private static extern bool IsWindowVisible(IntPtr window);
    [DllImport("user32.dll")] private static extern bool EnumWindows(EnumWindow callback, IntPtr param);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)] private static extern int GetClassName(IntPtr window, StringBuilder name, int count);
    [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(IntPtr window, out uint id);
    [DllImport("user32.dll")] private static extern bool GetGUIThreadInfo(uint thread, ref GuiThread info);
    [DllImport("user32.dll")] private static extern short GetAsyncKeyState(int key);
    [DllImport("user32.dll")] private static extern uint SendInput(uint count, Input[] input, int size);
}
