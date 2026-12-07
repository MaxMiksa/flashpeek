using System;
using System.Globalization;
using System.Runtime.InteropServices;
using System.Threading;

// The caller must verify the runner's executable and window ownership first.
internal static class PrimeWindow
{
    internal const string Owner = "FlashPeek.PrimeOwner";
    internal const string Style = "FlashPeek.PrimeOrigExStyle";
    internal const string Claimed = "FlashPeek.PrimeClaimed";

    internal static IntPtr EncodeStyle(uint style) { return new IntPtr((long)style + 1); }
    internal static uint DecodeStyle(IntPtr value) { return checked((uint)(value.ToInt64() - 1)); }

    internal static bool Claim(IntPtr window, uint pid)
    {
        if (window == IntPtr.Zero || pid == 0 || IntPtr.Size != 8) return false;
        try
        {
            using (var mutex = new Mutex(false, "Local\\FlashPeek.PrimeWindow." + pid.ToString(CultureInfo.InvariantCulture)))
            {
                bool acquired = false;
                try
                {
                    try { acquired = mutex.WaitOne(2000); }
                    catch (AbandonedMutexException) { acquired = true; }
                    if (!acquired) return false;
                    uint actual;
                    if (GetWindowThreadProcessId(window, out actual) == 0 || actual != pid ||
                        !SetProp(window, Claimed, new IntPtr(1))) return false;
                    var saved = GetProp(window, Style);
                    if (saved != IntPtr.Zero)
                    {
                        var raw = saved.ToInt64();
                        if (raw < 1 || raw > 0x100000000L) return false;
                        // Do not expose the empty shell when restoring opacity.
                        ShowWindow(window, 0);
                        if (IsWindowVisible(window)) return false;
                        SetLastError(0);
                        var previous = SetWindowLongPtr(window, -20, new IntPtr((long)DecodeStyle(saved)));
                        if (previous == IntPtr.Zero && Marshal.GetLastWin32Error() != 0) return false;
                        if (!SetWindowPos(window, IntPtr.Zero, 0, 0, 0, 0, 0x37)) return false;
                        RemoveProp(window, Style);
                    }
                    RemoveProp(window, Owner);
                    return true;
                }
                finally { if (acquired) mutex.ReleaseMutex(); }
            }
        }
        catch (UnauthorizedAccessException) { return false; }
        catch (System.IO.IOException) { return false; }
        catch (WaitHandleCannotBeOpenedException) { return false; }
    }

    [DllImport("kernel32.dll")] private static extern void SetLastError(uint error);
    [DllImport("user32.dll")] private static extern uint GetWindowThreadProcessId(IntPtr hwnd, out uint pid);
    [DllImport("user32.dll", CharSet = CharSet.Unicode, EntryPoint = "GetPropW")] private static extern IntPtr GetProp(IntPtr hwnd, string name);
    [DllImport("user32.dll", CharSet = CharSet.Unicode, EntryPoint = "SetPropW")] private static extern bool SetProp(IntPtr hwnd, string name, IntPtr value);
    [DllImport("user32.dll", CharSet = CharSet.Unicode, EntryPoint = "RemovePropW")] private static extern IntPtr RemoveProp(IntPtr hwnd, string name);
    [DllImport("user32.dll")] private static extern bool ShowWindow(IntPtr hwnd, int command);
    [DllImport("user32.dll")] private static extern bool IsWindowVisible(IntPtr hwnd);
    [DllImport("user32.dll", EntryPoint = "SetWindowLongPtrW", SetLastError = true)] private static extern IntPtr SetWindowLongPtr(IntPtr hwnd, int index, IntPtr value);
    [DllImport("user32.dll")] private static extern bool SetWindowPos(IntPtr hwnd, IntPtr after, int x, int y, int width, int height, uint flags);
}
