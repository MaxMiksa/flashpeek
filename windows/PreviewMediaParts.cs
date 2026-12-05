using System;
using System.Collections.Generic;
using System.IO;
using System.Net.Sockets;

internal sealed partial class PreviewRequest
{
    private sealed class PlaybackStream : IDisposable
    {
        internal string Extension;
        internal VideoFrameSession Frame;
        internal IDisposable Snapshot, Parents;
        internal FileStream Input;
        internal PreviewMediaStream Server;

        public void Dispose()
        {
            try { CloseVideoFrames(Frame); }
            finally
            {
                try { if (Server != null) Server.Dispose(); }
                finally
                {
                    try { if (Snapshot != null) Snapshot.Dispose(); }
                    finally { if (Parents != null) Parents.Dispose(); }
                }
            }
        }
    }
    private PlaybackStream mediaParts;
    private FileStream mediaCoverLease;

    // Take the lifetime lease while the probe's original read lock is still
    // held. A linked input keeps its resolved parents and original link chain.
    private void OfferPlaybackStream(Dictionary<string,object> data, string worker, string source, string ext,
        PreviewEdit.Version version, int duration)
    {
        var stream = new PlaybackStream { Extension = ext };
        try
        {
            if (linkedSource == null) stream.Parents = PreviewOverview.PinParents(source);
            string path;
            stream.Snapshot = OpenSnapshot(version, out path);
            if (!String.Equals(path, source, StringComparison.OrdinalIgnoreCase)) throw new IOException();
            var linked = stream.Snapshot as PreviewLinkedFile;
            stream.Input = linked == null ? (FileStream)stream.Snapshot : linked.Stream;
            data["playbackPending"] = true;
            ((Dictionary<string,object>)data["media"]).Remove("asset");
            if (duration != 0)
            {
                stream.Frame = CreateVideoFrameSession(worker, source, duration, data);
                data["videoFrame"] = true;
            }
            OfferSessionParts(data, "media", MediaOperations);
            mediaParts = stream;
        }
        finally { if (mediaParts != stream) stream.Dispose(); }
    }

    private object RequestMediaPart(int index, Func<bool> current)
    {
        // Share the publication gate with generic revision cancellation.
        // No media reads, filesystem opens or network waits take place here.
        lock (partsGate)
        {
            var stream = mediaParts;
            if (stream == null || index != 0 || !current()) return null;
            if (stream.Server == null)
            {
                try { stream.Server = new PreviewMediaStream(stream.Input, stream.Extension); }
                catch (SocketException) { return null; }
                finally
                {
                    if (stream.Server == null)
                    {
                        mediaParts = null;
                        stream.Dispose();
                    }
                }
                videoFrame = stream.Frame;
            }
            return new { url = stream.Server.Url };
        }
    }

    // Reap the frame decoder before releasing the pinned original.
    private void CancelMediaPlayback()
    {
        PlaybackStream stream;
        lock (partsGate)
        {
            stream = mediaParts;
            if (stream == null) return;
            mediaParts = null;
            videoFrame = null;
        }
        stream.Dispose();
    }

    private void CloseMediaParts()
    {
        if (mediaParts != null) CancelMediaPlayback();
        else CloseVideoFrames(videoFrame); // Legacy/staged playback also owns a decoder.
        if (mediaCoverLease != null) { mediaCoverLease.Dispose(); mediaCoverLease = null; }
    }
}
