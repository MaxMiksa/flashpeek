using System;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using Microsoft.Win32.SafeHandles;

internal unsafe sealed class PreviewRequestHost
{
    private const int Space = 0x20, Escape = 0x1B, KeyDown = 0x0100, KeyUp = 0x0101;
    private static readonly int[] Modifiers = { 0x10, 0x11, 0x12, 0x5B, 0x5C };
    private readonly string viewer, mediaWorker;
    private readonly EventWaitHandle wake, stop;
    private readonly WaitHandle[] signals;
    private readonly WaitHandle[] pageSignals;
    private readonly ShellSelection selection = new ShellSelection();
    private readonly PreviewImages images = new PreviewImages();
    private readonly Shared* shared;
    private PreviewRequest pending, active;
    private string activeSelection;
    private Input pendingInput;
    private long started;
    private bool pendingLaunched, pendingRetried;
    private RecycleWait recycling;
    private bool scheduledCleanup;
    private readonly Stopwatch clock = Stopwatch.StartNew();

    // Matches the native listener's fixed ABI; no file names cross this mapping.
    [StructLayout(LayoutKind.Sequential)]
    private struct Shared
    {
        internal int Sequence, Acknowledged;
        internal IntPtr Root, View, Focus;
        internal int Key, Scan;
        internal IntPtr DismissView;
        internal int Warmup, WatchFocus;
    }

    private IntPtr DismissView
    {
        get { return Interlocked.CompareExchange(ref shared->DismissView, IntPtr.Zero, IntPtr.Zero); }
        set { Interlocked.Exchange(ref shared->DismissView, value); }
    }

    private sealed class Input
    {
        internal readonly FileView View;
        internal readonly int Scan, Key, Generation;
        internal Input(FileView view, int scan, int key, int generation)
        { View = view; Scan = scan; Key = key; Generation = generation; }
    }

    private PreviewRequestHost(Shared* shared, EventWaitHandle wake, EventWaitHandle stop)
    {
        this.shared = shared;
        this.wake = wake;
        this.stop = stop;
        signals = new WaitHandle[] { stop, wake };
        pageSignals = new WaitHandle[] { wake };
        string folder = AppDomain.CurrentDomain.BaseDirectory;
        viewer = Path.Combine(folder, "Preview.exe");
        mediaWorker = Path.Combine(folder, "PreviewMedia.exe");
    }

    [STAThread]
    private static int Main(string[] args)
    {
        if (args.Length > 0 && args[0] == "--cli-worker") return PreviewCli.Worker(args);
        if (args.Length > 0 && args[0] == "--cli") return PreviewCli.Run(args, 1);
        if (args.Length > 0 && args[0].StartsWith("-", StringComparison.Ordinal)) return PreviewCli.Run(args);
        long map, signal, quit;
        if (args.Length != 3 || !Int64.TryParse(args[0], out map) || !Int64.TryParse(args[1], out signal) ||
            !Int64.TryParse(args[2], out quit) || map <= 0 || signal <= 0 || quit <= 0) return 2;
        var mapping = new IntPtr(map);
        // Keep the listener's state out of subsequently launched viewers and decoders.
        if (!SetHandleInformation(mapping, 1, 0) || !SetHandleInformation(new IntPtr(signal), 1, 0) ||
            !SetHandleInformation(new IntPtr(quit), 1, 0)) return 2;
        IntPtr view = MapViewOfFile(mapping, 2, 0, 0, new UIntPtr((uint)sizeof(Shared))); // FILE_MAP_WRITE
        if (view == IntPtr.Zero) return 2;
        try
        {
            using (var wake = AdoptEvent(signal))
            using (var stop = AdoptEvent(quit))
                new PreviewRequestHost((Shared*)view, wake, stop).Work();
            return 0;
        }
        catch (Exception error) { if (Expected(error)) return 1; throw; }
        finally { UnmapViewOfFile(view); CloseHandle(mapping); }
    }

    private static EventWaitHandle AdoptEvent(long native)
    {
        var handle = new EventWaitHandle(false, EventResetMode.AutoReset);
        handle.SafeWaitHandle.Dispose();
        handle.SafeWaitHandle = new SafeWaitHandle(new IntPtr(native), true);
        return handle;
    }

    private void Wake()
    {
        try { wake.Set(); }
        catch (ObjectDisposedException) { }
    }

    private Input TakeLatest()
    {
        int sequence = Volatile.Read(ref shared->Sequence);
        if (sequence == 0 || (sequence & 1) != 0 || sequence == Volatile.Read(ref shared->Acknowledged)) return null;
        IntPtr root = shared->Root, view = shared->View, focus = shared->Focus;
        int key = shared->Key, scan = shared->Scan;
        Thread.MemoryBarrier();
        if (sequence != Volatile.Read(ref shared->Sequence)) return null;
        Volatile.Write(ref shared->Acknowledged, sequence);
        FileView now;
        return (key == Space || key == Escape) && FileView.TryCapture(out now) &&
            now.Root == root && now.View == view && now.Focus == focus ? new Input(now, scan, key, sequence) : null;
    }

    private void Work()
    {
        Input deferred = null, lastSpace = null;
        long deferredDue = 0, lastSpaceAt = 0;
        try
        {
            // A key-down can start this process; don't touch any selection until key-up.
            if (Volatile.Read(ref shared->Sequence) == Volatile.Read(ref shared->Acknowledged) &&
                WaitHandle.WaitAny(signals, 350) != 1) return;
            while (!stop.WaitOne(0))
            {
                try
                {
                    CheckReplies();
                    var next = TakeLatest();
                    if (next != null)
                    {
                        long now = clock.ElapsedMilliseconds;
                        bool burst = next.Key == Space && lastSpace != null && now - lastSpaceAt < 150 &&
                            next.View.Root == lastSpace.View.Root && next.View.View == lastSpace.View.View &&
                            next.View.Focus == lastSpace.View.Focus;
                        lastSpace = next.Key == Space ? next : null;
                        lastSpaceAt = now;
                        if (burst)
                        {
                            if (deferred == null) deferredDue = now + 40;
                            deferred = next;
                        }
                        else
                        {
                            deferred = null;
                            StartRequest(next);
                            continue; // A worker may have consumed the wake for a newer ticket.
                        }
                    }
                    if (deferred != null && clock.ElapsedMilliseconds >= deferredDue)
                    {
                        next = deferred;
                        deferred = null;
                        StartRequest(next);
                        continue;
                    }
                }
                catch (Exception error)
                {
                    if (!Expected(error)) throw;
                    if (pending != null) DropPending();
                }
                if (active == null && pending == null && recycling == null && deferred == null)
                {
                    // The native listener handles a gesture racing this exit.
                    if (!wake.WaitOne(0)) return;
                    continue;
                }
                var waitSignals = recycling != null && recycling.ProcessExit != null
                    ? new[] { stop, wake, recycling.ProcessExit } : signals;
                long time = clock.ElapsedMilliseconds;
                int wait = recycling != null ? recycling.Remaining(time) :
                    pending != null ? (int)Math.Max(0, started + 10000 - time) :
                    active != null && active.AwaitingReplacement ? 1000 : Timeout.Infinite;
                if (deferred != null)
                {
                    int untilDeferred = (int)Math.Max(0, deferredDue - time);
                    wait = wait == Timeout.Infinite ? untilDeferred : Math.Min(wait, untilDeferred);
                }
                if (WaitHandle.WaitAny(waitSignals, wait) == 0) return;
            }
        }
        finally
        {
            DismissView = IntPtr.Zero;
            if (pending != null) DropPending();
            if (active != null) active.Dispose();
            if (recycling != null) recycling.Dispose();
            images.Dispose();
            selection.Dispose();
        }
    }

    private bool Current(Input input) { return input.Generation == Volatile.Read(ref shared->Sequence); }

    private bool Focused(Input input) { return !stop.WaitOne(0) && Current(input) && input.View.StillFocused(); }

    private bool Authorized(Input input, string selected)
    {
        return Focused(input) && String.Equals(selection.Read(input.View), selected, StringComparison.OrdinalIgnoreCase)
            && Focused(input);
    }

    private void StartRequest(Input input)
    {
        FileView view = input.View;
        int key = input.Key;
        bool sent = false, fileTarget = false;
        PreviewRequest request = null;
        try
        {
            if (!Current(input) || !view.StillFocused()) return;
            string selected = selection.Read(view);
            if (!Current(input) || !view.StillFocused()) return;
            if (active != null && view.View == DismissView &&
                (String.Equals(selected, activeSelection, StringComparison.OrdinalIgnoreCase) ||
                 String.Equals(selected, active.Original, StringComparison.OrdinalIgnoreCase)) &&
                active.CanDismiss())
            {
                active.Launch(viewer, true, key == Space);
                sent = true;
                return;
            }
            if (key == Escape) return;
            CheckReplies();
            if (pending != null) DropPending();
            fileTarget = PreviewRequest.IsLocalTarget(selected);
            if (!fileTarget) return;
            bool startedEarly = false;
            // Stage only calls begin when a format actually starts a worker.
            Action<PreviewRequest> begin = recycling == null
                ? (Action<PreviewRequest>)(candidate => {
                    try { candidate.Launch(viewer); startedEarly = true; }
                    catch (Exception error) { if (!Expected(error)) throw; } // Retry with a complete payload.
                }) : null;
            Volatile.Write(ref shared->WatchFocus, 1);
            try
            {
                request = PreviewRequest.Stage(selected, worker: mediaWorker, current: () => Focused(input),
                    begin: begin, publish: () => Authorized(input, selected), cache: images, cancellationSignals: signals);
            }
            finally { Volatile.Write(ref shared->WatchFocus, 0); }
            if (request == null) return;
            if (!startedEarly && !Focused(input)) return;
            SetPending(request, input, startedEarly);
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
                if (request != null)
                {
                    try { request.Cancel(); }
                    finally { request.Dispose(); }
                }
                if (!fileTarget && Current(input) && !HasModifiers() && view.StillFocused())
                {
                    // Restore the ordinary action only to the still-focused file view.
                    int detail = 1 | ((input.Scan & 0xFF) << 16);
                    PostMessage(view.Focus, KeyDown, new IntPtr(key), new IntPtr(detail));
                    PostMessage(view.Focus, KeyUp, new IntPtr(key), new IntPtr(unchecked((int)0xC0000000) | detail));
                }
            }
        }
    }

    private void SetPending(PreviewRequest request, Input input, bool launched)
    {
        request.Watch(Wake);
        if (!launched && recycling == null)
        {
            request.Launch(viewer);
            launched = true;
        }
        pending = request;
        pendingInput = input;
        pendingLaunched = launched;
        pendingRetried = false;
        started = clock.ElapsedMilliseconds;
    }

    private void CheckReplies()
    {
        if (active != null)
        {
            int generation = Volatile.Read(ref shared->Sequence);
            var next = active.CheckReplacement(mediaWorker, Wake,
                () => !stop.WaitOne(0) && pending == null && generation == Volatile.Read(ref shared->Sequence),
                images, signals);
            if (next != null)
            {
                active.Dispose();
                active = next;
                Wake();
            }
        }
        if (active != null && (active.Has("open") || active.Has("locate") || active.Has("closed") || active.Has("failed")))
        {
            var done = active;
            active = null;
            activeSelection = null;
            DismissView = IntPtr.Zero;
            using (done)
                if (done.Has("open") || done.Has("locate")) done.HandleFileAction();
        }
        if (active != null)
        {
            active.CheckSave();
            int sequence = Volatile.Read(ref shared->Sequence);
            if (active.HasPdf) active.CheckPdfPage(() => sequence == Volatile.Read(ref shared->Sequence), pageSignals);
            active.CheckArchiveEntry(() => sequence == Volatile.Read(ref shared->Sequence));
        }
        long now = clock.ElapsedMilliseconds;
        if (recycling != null)
        {
            bool exited = recycling.Exited(now);
            if (exited || recycling.Remaining(now) == 0)
            {
                recycling.Dispose();
                recycling = null;
                // If a PID was supplied, do not send a request to a runner that
                // still owns the single-instance slot at the handoff deadline.
                if (!exited && pending != null && !pendingLaunched) DropPending();
            }
        }
        if (pending == null) return;
        if (!pendingLaunched)
        {
            if (!Focused(pendingInput)) DropPending();
            else if (recycling == null)
            {
                if (!Authorized(pendingInput, pending.Original)) DropPending();
                else
                {
                    pending.Launch(viewer);
                    pendingLaunched = true;
                    started = clock.ElapsedMilliseconds;
                }
            }
            return;
        }
        if (pending.Has("ready"))
        {
            if (active != null) active.Dispose();
            active = pending;
            activeSelection = active.Original;
            pending = null;
            DismissView = active.CanDismiss() ? pendingInput.View.View : IntPtr.Zero;
            pendingInput = null;
            Wake(); // Commands can arrive between the ready marker and promotion.
            if (!scheduledCleanup)
            {
                scheduledCleanup = true;
                PreviewRequest.SchedulePrune();
            }
        }
        else if (pending.Has("failed") && pending.HasImage)
        {
            var input = pendingInput;
            var original = pending.Original;
            var notice = pending.ImageFailure(() => Authorized(input, original));
            DropPending();
            if (notice != null)
            {
                try { SetPending(notice, input, false); }
                catch { notice.Dispose(); throw; }
            }
        }
        else if (pending.Has("failed") || pending.Has("blocked") || pending.Has("closed") ||
            now - started >= 10000)
        {
            DropPending();
        }
        else if (!pendingRetried && pending.Has("recycle"))
        {
            recycling = new RecycleWait(pending.RecyclePid(), clock.ElapsedMilliseconds);
            pendingRetried = true;
            pendingLaunched = false;
        }
    }

    private void DropPending()
    {
        var request = pending;
        pending = null;
        pendingInput = null;
        try { request.Cancel(); }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        finally { request.Dispose(); }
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

    [DllImport("kernel32.dll")] private static extern IntPtr MapViewOfFile(IntPtr map, uint access, uint hi, uint lo, UIntPtr count);
    [DllImport("kernel32.dll")] private static extern bool UnmapViewOfFile(IntPtr view);
    [DllImport("kernel32.dll")] private static extern bool CloseHandle(IntPtr handle);
    [DllImport("kernel32.dll")] private static extern bool SetHandleInformation(IntPtr handle, uint mask, uint flags);
    [DllImport("user32.dll")] private static extern short GetAsyncKeyState(int key);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern bool PostMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
}
