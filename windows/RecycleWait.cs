using System;
using System.Runtime.InteropServices;
using System.Threading;
using Microsoft.Win32.SafeHandles;

// SYNCHRONIZE only: a marker never grants permission to inspect or stop a process.
internal sealed class RecycleWait : IDisposable
{
    internal readonly WaitHandle ProcessExit;
    private readonly long deadline;
    private readonly bool legacy, gone;

    internal RecycleWait(uint pid, long now)
    {
        if (pid == 0) { legacy = true; deadline = now + 160; return; }
        var handle = OpenProcess(0x00100000, false, pid);
        if (handle.IsInvalid)
        {
            // ERROR_INVALID_PARAMETER means the PID is already gone.
            gone = Marshal.GetLastWin32Error() == 87;
            deadline = gone ? now : now + 1500;
            handle.Dispose();
            return;
        }
        var wait = new EventWaitHandle(false, EventResetMode.ManualReset);
        wait.SafeWaitHandle.Dispose();
        wait.SafeWaitHandle = handle;
        ProcessExit = wait;
        deadline = now + 1500;
    }

    internal int Remaining(long now) { return (int)Math.Max(0, deadline - now); }
    internal bool Exited(long now) { return gone || (legacy ? Remaining(now) == 0 : ProcessExit != null && ProcessExit.WaitOne(0)); }
    public void Dispose() { if (ProcessExit != null) ProcessExit.Dispose(); }

    [DllImport("kernel32.dll", SetLastError = true)]
    private static extern SafeWaitHandle OpenProcess(uint access, bool inherit, uint pid);
}
