using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using Microsoft.Win32.SafeHandles;

internal unsafe sealed class PreviewRequestHost
{
    private const int Space = 0x20, Escape = 0x1B, KeyDown = 0x0100, KeyUp = 0x0101, NoReplay = -1;
    private static readonly int[] Modifiers = { 0x10, 0x11, 0x12, 0x5B, 0x5C };
    private readonly string viewer, mediaWorker;
    private readonly EventWaitHandle wake, stop;
    private readonly WaitHandle[] signals;
    private readonly WaitHandle[] pageSignals;
    private readonly ShellSelection selection = new ShellSelection();
    private readonly PreviewImages images = new PreviewImages(deferReclamation: true);
    private readonly Shared* shared;
    private PreviewRequest pending, active;
    private readonly List<PreviewRequest> comparisons = new List<PreviewRequest>();
    private string activeSelection;
    private IntPtr activeView;
    private Input pendingInput;
    private int pendingGeneration;
    private IntPtr pendingView;
    private long started;
    private bool pendingLaunched, pendingRetried, pendingComparison;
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
        internal int Resident, WatchFocus;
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
        viewer = Path.Combine(folder, "FlashPeek.exe");
        mediaWorker = Path.Combine(folder, "FlashPeekMedia.exe");
    }

    [STAThread]
    private static int Main(string[] args)
    {
        if (args.Length > 0 && args[0] == "--cli-worker") return PreviewCli.Worker(args);
        if (args.Length > 0 && args[0] == "--cli") return PreviewCli.Run(args, 1);
        if (args.Length > 0 && args[0].StartsWith("-", StringComparison.Ordinal)) return PreviewCli.Run(args);
        long map, signal, quit, owner;
        if (args.Length != 4 || !Int64.TryParse(args[0], out map) || !Int64.TryParse(args[1], out signal) ||
            !Int64.TryParse(args[2], out quit) || !Int64.TryParse(args[3], out owner) || owner <= 0 || map <= 0 || signal <= 0 || quit <= 0) return 2;
        var mapping = new IntPtr(map);
        // Keep the listener's state out of subsequently launched viewers and decoders.
        if (!SetHandleInformation(mapping, 1, 0) || !SetHandleInformation(new IntPtr(signal), 1, 0) ||
            !SetHandleInformation(new IntPtr(quit), 1, 0) || !SetHandleInformation(new IntPtr(owner), 1, 0)) return 2;
        IntPtr view = MapViewOfFile(mapping, 2, 0, 0, new UIntPtr((uint)sizeof(Shared))); // FILE_MAP_WRITE
        if (view == IntPtr.Zero) return 2;
        try
        {
            using (var wake = AdoptEvent(signal))
            using (var stop = AdoptEvent(quit))
            using (var parent = AdoptEvent(owner)) // Wait-only process handle, never signalled by us.
            {
                var abandoned = ThreadPool.RegisterWaitForSingleObject(parent, delegate {
                    try { stop.Set(); } catch (ObjectDisposedException) { }
                }, null, Timeout.Infinite, true);
                try { new PreviewRequestHost((Shared*)view, wake, stop).Work(); }
                finally
                {
                    abandoned.Unregister(null);
                    if (parent.WaitOne(0))
                    {
                        // A crashed tray cannot send its final idle-policy notification.
                        string entry = Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "FlashPeek.exe");
                        using (Process.Start(new ProcessStartInfo(entry, "--internal-resident") {
                            UseShellExecute = false, CreateNoWindow = true })) { }
                    }
                }
            }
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
        PreviewRequest.ChildServicesDrained += Wake;
        try
        {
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
                if (active == null && pending == null && recycling == null && deferred == null && comparisons.Count == 0)
                {
                    // The native listener handles a gesture racing this exit.
                    if (Volatile.Read(ref shared->Resident) != 0 || PreviewRequest.HasChildServices)
                    {
                        images.ClearIdleCache();
                        if (WaitHandle.WaitAny(signals) == 0) return;
                    }
                    else if (!wake.WaitOne(0)) return;
                    continue;
                }
                var waitSignals = recycling != null && recycling.ProcessExit != null
                    ? new[] { stop, wake, recycling.ProcessExit } : signals;
                long time = clock.ElapsedMilliseconds;
                int wait = recycling != null ? recycling.Remaining(time) :
                    pending != null ? (int)Math.Max(0, started + 10000 - time) :
                    comparisons.Count != 0 || active != null && (active.AwaitingReplacement || active.IsolatedPid() != 0) ?
                    1000 : Timeout.Infinite;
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
            PreviewRequest.ChildServicesDrained -= Wake;
            DismissView = IntPtr.Zero;
            if (pending != null) DropPending();
            if (active != null) active.Retire();
            foreach (var comparison in comparisons) comparison.Retire();
            if (recycling != null) recycling.Dispose();
            // Part jobs may still be unwinding with a callback into the mapped
            // listener state. Keep it and the shared cache alive until they drain.
            PreviewRequest.DrainRetirements();
            images.Dispose();
            selection.Dispose();
        }
    }

    private bool Current(Input input) { return input.Generation == Volatile.Read(ref shared->Sequence); }

    private bool Focused(Input input) { return !stop.WaitOne(0) && Current(input) && input.View.StillFocused(); }

    private bool Authorized(Input input, string original, ShellPreviewSelection multi)
    {
        if (!Focused(input)) return false;
        var selected = selection.Read(input.View);
        return (multi != null ? multi.SameAs(selected) :
            selected != null && selected.Count == 1 && String.Equals(selected.Current, original, StringComparison.OrdinalIgnoreCase))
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
            var captured = selection.Read(view);
            string selected = captured == null ? null : captured.Current;
            var multi = captured != null && captured.Count > 1 ? captured : null;
            if (!Current(input) || !view.StillFocused()) return;
            if (active != null && view.View == DismissView &&
                (active.ExplorerSelection != null ? active.ExplorerSelection.SameAs(captured) :
                 multi == null && (String.Equals(selected, activeSelection, StringComparison.OrdinalIgnoreCase) ||
                 String.Equals(selected, active.Original, StringComparison.OrdinalIgnoreCase))) &&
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
                    begin: begin, publish: () => Authorized(input, selected, multi), cache: images,
                    cancellationSignals: signals, sessionParts: true, explorerSelection: multi);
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
                    finally { request.Retire(); }
                }
                if (!fileTarget && input.Scan != NoReplay && Current(input) && !HasModifiers() && view.StillFocused())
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
        pendingGeneration = input.Generation;
        pendingView = input.View.View;
        pendingLaunched = launched;
        pendingRetried = false;
        pendingComparison = false;
        started = clock.ElapsedMilliseconds;
    }

    private void CheckReplies()
    {
        for (int i = comparisons.Count - 1; i >= 0; --i)
        {
            var comparison = comparisons[i];
            try
            {
                if (QueueRecyclingReplacement(ref comparison, true)) comparisons.RemoveAt(i);
                else if (Serve(ref comparison)) comparisons[i] = comparison;
                else comparisons.RemoveAt(i);
            }
            catch (Exception error)
            {
                if (!Expected(error)) throw;
                if (comparison == null) comparisons.RemoveAt(i);
                else comparisons[i] = comparison;
            }
        }
        if (active != null && (QueueRecyclingReplacement(ref active, false) || !Serve(ref active)))
        {
            activeSelection = null;
            activeView = IntPtr.Zero;
            DismissView = IntPtr.Zero;
        }
        else if (active != null) DismissView = active.CanDismiss() ? activeView : IntPtr.Zero;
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
                if (pending != null && !pendingLaunched)
                {
                    if (!exited) DropPending();
                    else pending.ResetRecycleLaunch();
                }
            }
        }
        if (pending == null) return;
        if (!pendingLaunched)
        {
            if (pendingGeneration != Volatile.Read(ref shared->Sequence) ||
                pendingInput != null && !Focused(pendingInput)) DropPending();
            else if (recycling == null)
            {
                if (pendingInput != null && !Authorized(pendingInput, pending.Original, pending.ExplorerSelection)) DropPending();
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
            if (pendingComparison)
            {
                comparisons.Add(pending);
                pending = null;
                pendingComparison = false;
                Wake();
                return;
            }
            if (active != null)
            {
                if (pending.IsolatedPid() != 0) comparisons.Add(active);
                else active.Retire();
            }
            active = pending;
            activeSelection = active.Original;
            pending = null;
            activeView = pendingView;
            DismissView = active.CanDismiss() ? activeView : IntPtr.Zero;
            pendingInput = null;
            Wake(); // Commands can arrive between the ready marker and promotion.
            if (!scheduledCleanup)
            {
                scheduledCleanup = true;
                PreviewRequest.SchedulePrune();
            }
        }
        else if (pending.Has("failed") && pending.HasImage && pendingInput != null)
        {
            var input = pendingInput;
            var original = pending.Original;
            var multi = pending.ExplorerSelection;
            var notice = pending.ImageFailure(() => Authorized(input, original, multi));
            DropPending();
            if (notice != null)
            {
                try { SetPending(notice, input, false); }
                catch { notice.Retire(); throw; }
            }
        }
        else if (pending.Has("failed") || pending.Has("blocked") || pending.Has("closed") ||
            now - started >= 10000)
        {
            DropPending();
        }
        else if (!pendingRetried && pending.Has("recycle"))
        {
            uint isolated = pending.IsolatedPid();
            recycling = new RecycleWait(isolated == 0 ? pending.RecyclePid() : isolated, clock.ElapsedMilliseconds);
            pendingRetried = true;
            pendingLaunched = false;
        }
    }

    private bool QueueRecyclingReplacement(ref PreviewRequest request, bool comparison)
    {
        if (pending != null || recycling != null) return false;
        int generation = Volatile.Read(ref shared->Acknowledged);
        var next = request.TakeRecyclingReplacement(() => !stop.WaitOne(0) &&
            generation == Volatile.Read(ref shared->Sequence));
        if (next == null) return false;
        uint isolated = next.IsolatedPid();
        recycling = new RecycleWait(isolated == 0 ? next.RecyclePid() : isolated, clock.ElapsedMilliseconds);
        pending = next; // Its watcher was installed when the reply was published.
        pendingInput = null;
        pendingGeneration = generation;
        pendingView = activeView;
        pendingLaunched = false;
        pendingRetried = true;
        pendingComparison = comparison;
        var retired = request;
        request = null;
        retired.Retire();
        return true;
    }

    private bool Serve(ref PreviewRequest request)
    {
        int generation = Volatile.Read(ref shared->Sequence);
        Func<bool> current = () => !stop.WaitOne(0) && generation == Volatile.Read(ref shared->Sequence);
        var next = request.CheckReplacement(mediaWorker, Wake, () => current() && pending == null, images, generation);
        if (next != null)
        {
            request.Retire();
            request = next;
            Wake();
        }
        bool fileAction = request.Has("open") || request.Has("locate");
        // A hidden renderer may stay warm, but never keep its old broker
        // session alive. "closed" acknowledges player teardown, not process exit.
        bool terminal = fileAction || request.Has("closed") || request.Has("failed") || request.Has("cancelled");
        uint pid = terminal ? 0 : request.IsolatedPid();
        bool exited = false;
        if (pid != 0)
            using (var runner = PreviewRequest.OpenRunner(Path.Combine(Path.GetDirectoryName(viewer), "FlashPeek.Runner.exe"), pid))
                exited = runner == null;
        if (terminal || exited)
        {
            var ended = request;
            request = null;
            try { if (fileAction) ended.HandleFileAction(); }
            finally { ended.Retire(); }
            return false;
        }
        request.CheckSave();
        request.CheckSourceChange();
        request.CheckContentActions(current, pageSignals);
        return true;
    }

    private void DropPending()
    {
        var request = pending;
        pending = null;
        pendingInput = null;
        try { request.Cancel(); }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
        finally { request.Retire(); }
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
