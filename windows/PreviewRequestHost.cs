using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.IO.Pipes;
using System.Security.AccessControl;
using System.Security.Principal;
using System.Text;
using System.Runtime;
using System.Runtime.InteropServices;
using System.Threading;
using Microsoft.Win32.SafeHandles;

internal unsafe sealed class PreviewRequestHost
{
    private const int Space = 0x20, Escape = 0x1B, KeyDown = 0x0100, KeyUp = 0x0101, NoReplay = -1;
    private const int IdleReclaimDelayMs = 1350;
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
    private CliPipe cli;
    private bool reclaimNeeded;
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
        if (args.Length == 1 && args[0] == "--clear-derivative-cache")
            using (var cache = new PreviewImages(false)) return cache.ClearDiskCache() ? 0 : 1;
        if (args.Length > 0 && args[0] == "--cli")
            return args.Length > 1 && args[1] == "--internal-cli-relay" ? PreviewCli.Relay(args) : PreviewCli.Run(args, 1);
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

    // A local, per-user/per-session endpoint. The path salt is for isolation,
    // not authentication. Windows enforces the user ACL; both peers check
    // the session, and the launcher also verifies the server executable.
    internal sealed class CliPipe : IDisposable
    {
        private const int MaxClients = 8, MaxPayload = 140000;
        private const uint Magic = 0x31435046; // FPC1 (little endian)
        private static readonly Encoding WireText = new UnicodeEncoding(false, false, true);
        private readonly object gate = new object();
        private readonly Action wake;
        private string name;
        private PipeSecurity security;
        private uint session;
        private NamedPipeServerStream listener;
        private int clients, admitted, completed;
        private bool stopped;

        private CliPipe(Action wake) { this.wake = wake; }

        internal static unsafe string Name(string host, SecurityIdentifier user, uint session)
        {
            // Hash exactly the UTF-16 units written by Win32, not a marshaled
            // StringBuilder's inferred length (explicit input length omits the NUL).
            const uint Uppercase = 0x200;
            int capacity = LCMapStringEx("", Uppercase, host, host.Length, null, 0,
                IntPtr.Zero, IntPtr.Zero, IntPtr.Zero);
            if (capacity == 0) throw new Win32Exception();
            var canonical = new char[capacity];
            ulong hash = 14695981039346656037UL;
            fixed (char* output = canonical)
            {
                int chars = LCMapStringEx("", Uppercase, host, host.Length, output, capacity,
                    IntPtr.Zero, IntPtr.Zero, IntPtr.Zero);
                if (chars == 0) throw new Win32Exception();
                for (int i = 0; i < chars; ++i) hash = unchecked((hash ^ output[i]) * 1099511628211UL);
            }
            return "FlashPeek.Cli.v1." + user.Value + "." + session.ToString(System.Globalization.CultureInfo.InvariantCulture) +
                "." + hash.ToString("x16", System.Globalization.CultureInfo.InvariantCulture);
        }

        internal static CliPipe Start(Action wake)
        {
            var service = new CliPipe(wake);
            try
            {
                using (var identity = WindowsIdentity.GetCurrent())
                {
                    service.session = (uint)Process.GetCurrentProcess().SessionId;
                    service.name = Name(typeof(PreviewRequestHost).Assembly.Location, identity.User, service.session);
                    service.security = new PipeSecurity();
                    service.security.SetAccessRuleProtection(true, false);
                    service.security.AddAccessRule(new PipeAccessRule(new SecurityIdentifier(WellKnownSidType.NetworkSid, null),
                        PipeAccessRights.FullControl, AccessControlType.Deny));
                    service.security.AddAccessRule(new PipeAccessRule(LogonSid(identity),
                        PipeAccessRights.ReadWrite | PipeAccessRights.CreateNewInstance, AccessControlType.Allow));
                }
                lock (service.gate) service.Listen();
            }
            catch (Exception error) { if (!PreviewCli.Expected(error)) throw; }
            return service;
        }

        private static SecurityIdentifier LogonSid(WindowsIdentity identity)
        {
            // TokenLogonSid returns one SID_AND_ATTRIBUTES in a TOKEN_GROUPS.
            // A logon SID is scoped more narrowly than granting the account
            // SID (which can be present in other Terminal Services sessions).
            int bytes;
            GetTokenInformation(identity.Token, 28, IntPtr.Zero, 0, out bytes);
            if (bytes < IntPtr.Size * 3 || bytes > 4096) throw new Win32Exception();
            IntPtr buffer = Marshal.AllocHGlobal(bytes);
            try
            {
                if (!GetTokenInformation(identity.Token, 28, buffer, bytes, out bytes) ||
                    Marshal.ReadInt32(buffer) != 1) throw new Win32Exception();
                return new SecurityIdentifier(Marshal.ReadIntPtr(buffer, IntPtr.Size));
            }
            finally { Marshal.FreeHGlobal(buffer); }
        }

        private void Listen()
        {
            if (stopped || name == null || listener != null || clients >= MaxClients) return;
            try
            {
                listener = new NamedPipeServerStream(name, PipeDirection.InOut, MaxClients,
                    PipeTransmissionMode.Byte, PipeOptions.Asynchronous, 4096, 4096, security);
                listener.BeginWaitForConnection(Accept, listener);
            }
            catch (Exception error)
            {
                if (listener != null) { listener.Dispose(); listener = null; }
                if (!PreviewCli.Expected(error)) throw;
                // If the namespace is unavailable, the native launcher uses the cold path.
            }
        }

        private void Accept(IAsyncResult result)
        {
            var pipe = (NamedPipeServerStream)result.AsyncState;
            lock (gate)
            {
                if (listener != pipe) return; // Shutdown disposed the outstanding accept.
                listener = null;
                try
                {
                    pipe.EndWaitForConnection(result);
                    var thread = new Thread(() => Serve(pipe)) { IsBackground = true, Name = "FlashPeek CLI session" };
                    thread.SetApartmentState(ApartmentState.STA);
                    thread.Start();
                    clients++; // Serve's cleanup cannot take the gate until we release it.
                }
                catch (Exception error)
                {
                    pipe.Dispose();
                    if (!PreviewCli.Expected(error)) throw;
                }
                Listen();
            }
        }

        private static void Read(NamedPipeServerStream pipe, byte[] bytes, long deadline)
        {
            for (int offset = 0; offset < bytes.Length;)
            {
                var read = pipe.BeginRead(bytes, offset, bytes.Length - offset, null, null);
                int count;
                using (var done = read.AsyncWaitHandle)
                {
                    if (!done.WaitOne((int)Math.Max(0, deadline - GetTickCount64())))
                    {
                        CancelIoEx(pipe.SafePipeHandle, IntPtr.Zero);
                        // EndRead owns completion; don't close its event while
                        // the CLR's overlapped callback can still signal it.
                        try { pipe.EndRead(read); } catch (IOException) { }
                        throw new IOException("CLI handshake timed out.");
                    }
                    count = pipe.EndRead(read);
                }
                if (count == 0) throw new EndOfStreamException();
                offset += count;
            }
        }

        private void Serve(NamedPipeServerStream pipe)
        {
            bool reserved = false;
            try
            {
                uint peer;
                if (!GetNamedPipeClientSessionId(pipe.SafePipeHandle, out peer) || peer != session) return;
                long deadline = GetTickCount64() + 500;
                var header = new byte[8];
                Read(pipe, header, deadline);
                int size = BitConverter.ToInt32(header, 4);
                if (BitConverter.ToUInt32(header, 0) != Magic || size < 20 || size > MaxPayload) return;
                var body = new byte[size];
                Read(pipe, body, deadline);
                IntPtr source;
                bool newWindow;
                string cwd;
                string[] args;
                using (var reader = new BinaryReader(new MemoryStream(body, false)))
                {
                    source = new IntPtr(reader.ReadInt64());
                    newWindow = reader.ReadInt32() != 0;
                    cwd = ReadString(reader);
                    int count = reader.ReadInt32();
                    if (count < 0 || count > (size - reader.BaseStream.Position) / 4 || !Path.IsPathRooted(cwd)) return;
                    args = new string[count];
                    for (int i = 0; i < count; i++) args[i] = ReadString(reader);
                    if (reader.BaseStream.Position != size) return;
                }
                lock (gate)
                {
                    if (stopped) return;
                    admitted++;
                    reserved = true;
                    // A committed CLI editor outlives tray shutdown, just like
                    // the standalone broker. It never uses the mapped state.
                    Thread.CurrentThread.IsBackground = false;
                }
                pipe.WriteByte(0xA1);
                var commit = new byte[1];
                Read(pipe, commit, deadline);
                if (commit[0] != 0xA2) return;
                try
                {
                    using (var reply = new PreviewCli.Reply(pipe))
                        reply.Write(10 + PreviewCli.Run(args, reply: reply, cwd: cwd, newWindow: newWindow, source: source));
                }
                finally { Interlocked.Increment(ref completed); }
            }
            catch (Exception error) { if (!PreviewCli.Expected(error)) throw; }
            finally
            {
                pipe.Dispose();
                lock (gate)
                {
                    clients--;
                    if (reserved) admitted--;
                    Listen();
                    if (!stopped && reserved) wake();
                }
            }
        }

        private static string ReadString(BinaryReader reader)
        {
            int size = reader.ReadInt32();
            if (size < 0 || (size & 1) != 0 || size > reader.BaseStream.Length - reader.BaseStream.Position)
                throw new IOException("Invalid CLI argument size.");
            string value = WireText.GetString(reader.ReadBytes(size));
            if (value.IndexOf('\0') >= 0) throw new IOException("Invalid CLI argument.");
            return value;
        }

        internal bool HasClients { get { lock (gate) return admitted != 0; } }
        internal int Completed { get { return Volatile.Read(ref completed); } }

        internal bool TryStopIdle()
        {
            lock (gate)
            {
                if (admitted != 0) return false;
                Dispose();
                return true;
            }
        }

        public void Dispose()
        {
            lock (gate)
            {
                stopped = true;
                if (listener != null)
                {
                    var pending = listener;
                    listener = null;
                    pending.Dispose();
                }
            }
        }

        [DllImport("advapi32.dll", SetLastError = true)]
        private static extern bool GetTokenInformation(IntPtr token, int kind, IntPtr data, int capacity, out int size);
        [DllImport("kernel32.dll")] private static extern bool CancelIoEx(SafePipeHandle pipe, IntPtr operation);
        [DllImport("kernel32.dll")] private static extern bool GetNamedPipeClientSessionId(SafePipeHandle pipe, out uint session);
        [DllImport("kernel32.dll", CharSet = CharSet.Unicode, ExactSpelling = true, SetLastError = true)]
        private static extern unsafe int LCMapStringEx(string locale, uint flags, string input, int length,
            char* output, int capacity, IntPtr version, IntPtr reserved, IntPtr sort);
        [DllImport("kernel32.dll")] private static extern long GetTickCount64();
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
        long deferredDue = 0, lastSpaceAt = 0, reclaimDue = 0;
        int reclaimedCli = 0;
        bool shellPrewarmed = false;
        cli = CliPipe.Start(Wake);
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
                    if (Volatile.Read(ref shared->Resident) != 0 || PreviewRequest.HasChildServices || cli.HasClients)
                    {
                        images.ClearIdleCache();
                        if (!shellPrewarmed && Volatile.Read(ref shared->Resident) != 0)
                        {
                            if (wake.WaitOne(0)) continue;
                            shellPrewarmed = true;
                            selection.Prewarm(); // Owned and released on this same STA.
                            continue;
                        }
                        bool idle = !PreviewRequest.HasChildServices && !cli.HasClients;
                        int completedCli = cli.Completed;
                        if (idle && (reclaimNeeded || completedCli != reclaimedCli))
                        {
                            long now = clock.ElapsedMilliseconds;
                            if (reclaimDue == 0) reclaimDue = now + IdleReclaimDelayMs;
                            int waitForIdle = (int)Math.Max(0, reclaimDue - now);
                            // Retiring requests and the write-behind cache can
                            // still own the large buffers we want to reclaim.
                            if (waitForIdle == 0 &&
                                (PreviewRequest.HasRetirements || images.HasIdleWork)) waitForIdle = 100;
                            int signal = WaitHandle.WaitAny(signals, waitForIdle);
                            if (signal == 0) return;
                            if (signal == 1) { reclaimDue = 0; continue; }
                            if (waitForIdle != 0) continue;
                            if (Volatile.Read(ref shared->Resident) == 0 ||
                                Volatile.Read(ref shared->Sequence) != Volatile.Read(ref shared->Acknowledged) ||
                                PreviewRequest.HasChildServices || cli.HasClients || cli.Completed != completedCli)
                            {
                                reclaimDue = 0;
                                continue;
                            }

                            reclaimDue = 0;
                            reclaimNeeded = false;
                            reclaimedCli = completedCli;
                            lastSpace = null;
                            // Background GC where possible; CompactOnce is
                            // honored by the next blocking full collection.
                            GCSettings.LargeObjectHeapCompactionMode = GCLargeObjectHeapCompactionMode.CompactOnce;
                            GC.Collect(GC.MaxGeneration, GCCollectionMode.Optimized, blocking: false);
                            // A wake racing the GC must not also pay for a trim.
                            signal = WaitHandle.WaitAny(signals, 0);
                            if (signal == 0) return;
                            if (signal == 1) continue;
                            if (Volatile.Read(ref shared->Resident) != 0 &&
                                Volatile.Read(ref shared->Sequence) == Volatile.Read(ref shared->Acknowledged) &&
                                !cli.HasClients && cli.Completed == completedCli)
                                SetProcessWorkingSetSize(GetCurrentProcess(), new IntPtr(-1), new IntPtr(-1));
                        }
                        reclaimDue = 0;
                        if (WaitHandle.WaitAny(signals) == 0) return;
                    }
                    else if (!wake.WaitOne(0) && cli.TryStopIdle()) return;
                    continue;
                }
                reclaimDue = 0;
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
            cli.Dispose();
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

    private ShellPreviewSelection ReadSelection(Input input)
    {
        return selection.Read(input.View, () => Focused(input), delay => WaitHandle.WaitAny(signals, delay));
    }

    private bool Authorized(Input input, string original, ShellPreviewSelection multi)
    {
        if (!Focused(input)) return false;
        var selected = ReadSelection(input);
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
            var captured = ReadSelection(input);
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
            reclaimNeeded = true;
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
            LaunchPending(request, input);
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

    private void LaunchPending(PreviewRequest request, Input input)
    {
        if (input != null && request.TryDeliverWarm(viewer, input.View.Root,
            () => Current(input) && input.View.StillFocused()) != 0) return;
        if (input == null || Focused(input)) request.Launch(viewer);
        else request.Cancel();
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
                    LaunchPending(pending, pendingInput);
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
        else if (pending.Has("failed") || pending.Has("blocked") || pending.Has("closed") || pending.Has("cancelled") ||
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
    [DllImport("kernel32.dll")] private static extern IntPtr GetCurrentProcess();
    [DllImport("kernel32.dll")] private static extern bool SetProcessWorkingSetSize(IntPtr process, IntPtr minimum, IntPtr maximum);
    [DllImport("user32.dll")] private static extern short GetAsyncKeyState(int key);
    [DllImport("user32.dll", CharSet = CharSet.Unicode)]
    private static extern bool PostMessage(IntPtr window, uint message, IntPtr wParam, IntPtr lParam);
}
