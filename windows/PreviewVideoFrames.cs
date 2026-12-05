using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using System.Web.Script.Serialization;

internal sealed partial class PreviewRequest
{
    private const string FrameCommand = "video-frame.json", FrameWork = "video-frame.work";
    private const int FrameIdleMs = 15000; // Playback's independent source lease stays live.
    private volatile VideoFrameSession videoFrame; // The source lease is installed before publishing this session.

    // All state and process ownership are on the host's session pump. Only
    // pipe reads and wake notifications run off-thread.
    private sealed class VideoFrameSession
    {
        internal long Revision;
        internal int Duration;
        internal bool Large;
        internal string Worker, Source;
        internal readonly Queue<string> Assets = new Queue<string>();
        internal VideoFrameCommand Pending;
        internal VideoFrameFlight Flight;
        internal VideoFrameDecoder Decoder;
        internal Timer Timer;
        internal int Deadline;
    }

    private sealed class VideoFrameCommand
    {
        internal long Revision;
        internal int Position;
        internal bool Copy, Invalid;
    }

    private sealed class VideoFrameFlight : IDisposable
    {
        internal VideoFrameCommand Command;
        internal string Output;
        internal IDisposable Parents, Directory;
        internal Task<string> Read;
        internal bool Discard;

        public void Dispose()
        {
            try { if (Output != null) File.Delete(Output); }
            catch (IOException) { } // The allowlisted session cleanup can retry a transient asset lock.
            catch (UnauthorizedAccessException) { }
            finally
            {
                try { if (Directory != null) Directory.Dispose(); }
                finally { if (Parents != null) Parents.Dispose(); }
            }
        }
    }

    private sealed class VideoFrameDecoder : IDisposable
    {
        private readonly Process job;
        private readonly Stream input;
        private readonly StreamReader output;

        internal VideoFrameDecoder(VideoFrameSession session)
        {
            job = Process.Start(new ProcessStartInfo(session.Worker, "video-frame-session \"" + session.Source +
                "\" --ext " + Path.GetExtension(session.Source).TrimStart('.').ToLowerInvariant() +
                (session.Large ? " --large-frame" : ""))
            {
                UseShellExecute = false, CreateNoWindow = true, RedirectStandardInput = true, RedirectStandardOutput = true,
                WorkingDirectory = Path.GetDirectoryName(session.Worker), StandardOutputEncoding = Utf8
            });
            if (job == null) throw new IOException();
            input = job.StandardInput.BaseStream;
            output = job.StandardOutput;
        }

        internal void Send(string line)
        {
            // The worker protocol is UTF-8 with no BOM, irrespective of the Windows ACP.
            byte[] bytes = Utf8.GetBytes(line + "\n");
            input.Write(bytes, 0, bytes.Length);
            input.Flush();
        }

        internal Task<string> Read(Action wake)
        {
            var read = output.ReadLineAsync();
            read.ContinueWith(done => {
                if (done.IsFaulted) GC.KeepAlive(done.Exception);
                if (wake != null) wake();
            }, CancellationToken.None, TaskContinuationOptions.ExecuteSynchronously, TaskScheduler.Default);
            return read;
        }

        public void Dispose()
        {
            try
            {
                try { if (!job.HasExited) job.Kill(); }
                catch (InvalidOperationException) { }
                catch (Win32Exception)
                {
                    input.Dispose(); // EOF is also terminal, including while a codec call is blocked.
                    if (!job.WaitForExit(2000)) throw;
                }
                job.WaitForExit();
            }
            finally
            {
                try { input.Dispose(); }
                finally
                {
                    try { output.Dispose(); }
                    finally { job.Dispose(); }
                }
            }
        }
    }

    private static VideoFrameSession CreateVideoFrameSession(string worker, string source, int duration,
        Dictionary<string, object> data)
    {
        var media = (Dictionary<string,object>)data["media"];
        return new VideoFrameSession { Worker = worker, Source = source, Duration = duration,
            Large = (int)media["width"] * (int)media["height"] > 3000000 };
    }

    private static void ArmFrameDeadline(VideoFrameSession session, Action wake, int milliseconds)
    {
        session.Deadline = unchecked(Environment.TickCount + milliseconds);
        if (wake == null) return;
        if (session.Timer == null)
            session.Timer = new Timer(_ => wake(), null, milliseconds, Timeout.Infinite);
        else session.Timer.Change(milliseconds, Timeout.Infinite);
    }

    private static bool FrameExpired(VideoFrameSession session)
    {
        return unchecked(Environment.TickCount - session.Deadline) >= 0;
    }

    private static void StopVideoFrameDecoder(VideoFrameSession session)
    {
        var decoder = session.Decoder;
        session.Decoder = null;
        if (session.Timer != null) { session.Timer.Dispose(); session.Timer = null; }
        if (decoder != null) decoder.Dispose();
    }

    private static void CloseVideoFrames(VideoFrameSession session)
    {
        if (session == null) return;
        session.Pending = null;
        var flight = session.Flight;
        session.Flight = null;
        try { StopVideoFrameDecoder(session); }
        finally { if (flight != null) flight.Dispose(); }
    }

    private void TakeVideoFrameCommand(VideoFrameSession session)
    {
        if (!Has(FrameCommand)) return;
        long revision;
        Dictionary<string,object> command;
        using (PreviewOverview.PinParents(directory))
        using (PreviewOverview.Pin(directory))
        {
            // Claim this exact revision before reading. Deleting the public
            // mailbox after a read could delete a newer atomic replacement.
            string work = Path.Combine(directory, FrameWork);
            try { File.Move(Path.Combine(directory, FrameCommand), work); }
            catch (FileNotFoundException) { return; }
            try { command = TakeCommand(work, out revision); }
            finally { File.Delete(work); }
        }
        if (command == null || revision <= session.Revision) return;
        session.Revision = revision;
        object value, copy, cancel;
        bool hasCopy = command.TryGetValue("copyToClipboard", out copy);
        bool cancelOnly = command.Count == 2 && command.TryGetValue("cancel", out cancel) && Object.Equals(cancel, true);
        bool valid = command.Count == (hasCopy ? 3 : 2) && (!hasCopy || copy is bool) &&
            command.TryGetValue("positionMs", out value) && value is int &&
            (int)value >= 0 && (int)value <= session.Duration;
        session.Pending = cancelOnly ? null : new VideoFrameCommand {
            Revision = revision, Position = valid ? (int)command["positionMs"] : 0, Copy = Object.Equals(copy, true), Invalid = !valid
        };

        var flight = session.Flight;
        if (flight == null || flight.Discard) return;
        flight.Discard = true;
        if (!flight.Read.IsCompleted)
        {
            try { session.Decoder.Send("cancel"); }
            catch (Exception e)
            {
                if (!FrameIoError(e)) throw;
                session.Flight = null;
                using (flight) StopVideoFrameDecoder(session);
            }
        }
    }

    private void FinishVideoFrame(VideoFrameSession session, Func<bool> current)
    {
        var flight = session.Flight;
        session.Flight = null;
        using (flight)
        {
            var item = flight.Command;
            var reply = new Dictionary<string, object> { { "revision", item.Revision } };
            string failure = "media-failed", kind = "jpg";
            if (!flight.Read.IsCompleted)
            {
                failure = "timeout";
                StopVideoFrameDecoder(session); // The codec didn't return until its deadline.
            }
            else
            {
                string line = flight.Read.Status == TaskStatus.RanToCompletion ? flight.Read.Result : null;
                if (line == null) StopVideoFrameDecoder(session); // Crash / broken pipe; next revision may reopen.
                else if (!flight.Discard && current() && line.Length <= 1024)
                {
                    try
                    {
                        var result = new JavaScriptSerializer { MaxJsonLength = 1024, RecursionLimit = 3 }
                            .Deserialize<Dictionary<string, object>>(line);
                        object status;
                        if (result != null && result.TryGetValue("status", out status) &&
                            string.Equals(status as string, "fatal", StringComparison.Ordinal))
                            StopVideoFrameDecoder(session);
                        else if (result != null && !result.ContainsKey("status"))
                            failure = MediaWorker.ValidateImage(result, "video-frame", flight.Output, current,
                                reply, ref kind, 1, item.Position, item.Copy);
                    }
                    catch (Exception e) { if (!FrameIoError(e) && !(e is ArgumentException)) throw; StopVideoFrameDecoder(session); }
                }
                if (session.Decoder != null) ArmFrameDeadline(session, sessionWake, FrameIdleMs);
            }
            if (flight.Discard || !current()) return;
            reply["status"] = failure ?? "ok";
            if (failure == null)
            {
                object next;
                if (reply.TryGetValue("nextPositionMs", out next) && (int)next > session.Duration)
                    reply.Remove("nextPositionMs");
                reply["asset"] = Path.GetFileName(flight.Output);
                reply["positionMs"] = item.Position;
            }
            PublishOperation("video-frame", reply);
            if (failure == null)
            {
                session.Assets.Enqueue(flight.Output);
                flight.Output = null;
            }
        }
    }

    private static bool FrameIoError(Exception e)
    { return e is IOException || e is UnauthorizedAccessException || e is Win32Exception || e is InvalidOperationException; }

    private void StartVideoFrame(VideoFrameSession session)
    {
        var item = session.Pending;
        session.Pending = null;
        string failure = item.Invalid ? "invalid" : "media-failed";
        var flight = new VideoFrameFlight { Command = item };
        try
        {
            flight.Parents = PreviewOverview.PinParents(directory);
            flight.Directory = PreviewOverview.Pin(directory);
            if (!item.Invalid)
            {
                if (session.Assets.Count >= 2)
                {
                    failure = "busy";
                    File.Delete(session.Assets.Peek());
                    session.Assets.Dequeue();
                    failure = "media-failed";
                }
                string output = Path.Combine(directory, "video-frame-" + Guid.NewGuid().ToString("N") + ".jpg");
                if (session.Decoder == null) session.Decoder = new VideoFrameDecoder(session);
                ArmFrameDeadline(session, sessionWake, session.Large ? 3450 : 1250);
                flight.Output = output;
                session.Decoder.Send(item.Position.ToString(CultureInfo.InvariantCulture) + "\t" +
                    (item.Copy ? "1" : "0") + "\t" + output);
                flight.Read = session.Decoder.Read(sessionWake);
                session.Flight = flight;
                return;
            }
        }
        catch (Exception e)
        {
            if (!FrameIoError(e)) throw;
            if (failure != "busy") StopVideoFrameDecoder(session);
        }
        finally
        {
            if (session.Flight == null)
                using (flight)
                    if (flight.Directory != null && LiveSession())
                        PublishOperation("video-frame", new { revision = item.Revision, status = failure });
        }
    }

    internal void CheckVideoFrame(Func<bool> keepWorking)
    {
        var session = videoFrame;
        if (session == null || session.Decoder == null && !Has(FrameCommand)) return;
        Func<bool> current = () => keepWorking() && LiveSession();
        try
        {
            if (!current()) { CloseVideoFrames(session); return; }
            TakeVideoFrameCommand(session);
            if (session.Flight != null && (session.Flight.Read.IsCompleted || FrameExpired(session)))
                FinishVideoFrame(session, current);
            if (session.Flight == null && session.Decoder != null && FrameExpired(session))
                StopVideoFrameDecoder(session);
            if (session.Flight == null && session.Pending != null && current())
            {
                StartVideoFrame(session);
                if (session.Flight != null && session.Flight.Read.IsCompleted)
                    FinishVideoFrame(session, current);
            }
        }
        catch (Exception e)
        {
            if (!FrameIoError(e)) throw;
            CloseVideoFrames(session);
        }
    }

    internal void CheckContentActions(Func<bool> current, WaitHandle[] cancellation = null)
    {
        if (partLanes != null) CheckSessionParts(current);
        else if (HasPdf) CheckPdfPage(current, cancellation);
        CheckTextChunk(current);
        CheckVideoFrame(current);
        CheckAnimation(current);
        CheckChildWindow(current);
        CheckArchiveEntry(current, cancellation);
    }
}
