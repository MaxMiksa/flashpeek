using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.IO;
using System.Threading;

internal sealed partial class PreviewRequest
{
    private volatile VideoFrameSession videoFrame; // Deferred playback publishes its verified asset before this flag.
    private sealed class VideoFrameSession
    {
        internal long Revision;
        internal int Duration;
        internal bool TimedOut;
        internal string Worker;
        internal readonly Queue<string> Assets = new Queue<string>();
    }

    internal void CheckVideoFrame(Func<bool> keepWorking, WaitHandle[] cancellation = null)
    {
        var session = videoFrame;
        if (session == null || !LiveSession() || !Has("video-frame.json")) return;
        using (PreviewOverview.PinParents(directory))
        using (PreviewOverview.Pin(directory))
        {
            long revision;
            var command = TakeCommand(Path.Combine(directory, "video-frame.json"), out revision);
            if (command == null || revision <= session.Revision) return;
            session.Revision = revision;
            var reply = new Dictionary<string, object> { { "revision", revision }, { "status", "invalid" } };
            object value, copy;
            bool hasCopy = command.TryGetValue("copyToClipboard", out copy);
            Func<bool> current = () => keepWorking() && LiveSession();
            string pending = null;
            try
            {
                if (command.Count == (hasCopy ? 3 : 2) && (!hasCopy || copy is bool) &&
                    command.TryGetValue("positionMs", out value) && value is int &&
                    (int)value >= 0 && (int)value <= session.Duration && current())
                {
                    if (session.Assets.Count >= 2)
                    {
                        try { File.Delete(session.Assets.Peek()); session.Assets.Dequeue(); }
                        catch (IOException) { reply["status"] = "busy"; }
                        catch (UnauthorizedAccessException) { reply["status"] = "busy"; }
                    }
                    if (session.TimedOut) reply["status"] = "timeout";
                    else if (session.Assets.Count < 2)
                    {
                        // Output extension is JPEG; the decoder's input
                        // hint comes from the staged playback asset.
                        pending = Path.Combine(directory, "video-frame-" + Guid.NewGuid().ToString("N") + ".jpg");
                        string kind, failure = "media-failed";
                        try
                        {
                            failure = MediaWorker.Prepare(session.Worker, "video-frame", playbackAsset, pending,
                                current, reply, out kind, cancellation: cancellation,
                                positionMs: (int)value, copy: Object.Equals(copy, true));
                        }
                        catch (IOException) { }
                        catch (UnauthorizedAccessException) { }
                        catch (Win32Exception) { }
                        catch (InvalidOperationException) { }
                        reply["status"] = failure ?? "ok";
                        if (failure == "timeout") session.TimedOut = true;
                        if (failure == null)
                        {
                            object next;
                            if (reply.TryGetValue("nextPositionMs", out next) && (int)next > session.Duration)
                                reply.Remove("nextPositionMs");
                            reply["asset"] = Path.GetFileName(pending);
                            reply["positionMs"] = value;
                        }
                    }
                }
                if (!current()) return;
                PublishOperation("video-frame", reply);
                if (Object.Equals(reply["status"], "ok"))
                {
                    session.Assets.Enqueue(pending);
                    pending = null;
                }
            }
            finally { if (pending != null) File.Delete(pending); }
        }
    }

    internal void CheckContentActions(Func<bool> current, WaitHandle[] cancellation = null)
    {
        if (partLanes != null) CheckSessionParts(current);
        else if (HasPdf) CheckPdfPage(current, cancellation);
        CheckTextChunk(current);
        CheckVideoFrame(current, cancellation);
        CheckAnimation(current);
        CheckChildWindow(current);
        CheckArchiveEntry(current, cancellation);
    }
}
