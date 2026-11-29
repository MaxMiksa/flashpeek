using System;
using System.Collections.Generic;
using System.IO;
using System.Security.Cryptography;

internal sealed partial class PreviewRequest
{
    // Created under the original probe's read lock. Do not allow a replaced
    // source (even a same-length replacement) to supply bytes for this cover.
    private sealed class PlaybackCopy : IDisposable
    {
        internal string Worker, Source, Target;
        internal int Duration;
        internal long Length;
        internal IDisposable Parents;
        internal FileStream Pin;
        public void Dispose()
        {
            if (Pin != null) { Pin.Dispose(); Pin = null; }
            if (Parents != null) { Parents.Dispose(); Parents = null; }
        }
    }
    private PlaybackCopy mediaParts;
    private FileStream mediaCoverLease;

    private void OfferPlaybackCopy(Dictionary<string,object> data, string worker, string source, string target,
        PreviewEdit.Version version, int duration)
    {
        var copy = new PlaybackCopy { Worker = worker, Source = source, Target = target, Length = version.Length, Duration = duration };
        try
        {
            copy.Parents = PreviewOverview.PinParents(source);
            copy.Pin = PreviewLinkedFile.OpenLocal(source, FileAccess.Read, FileShare.Read);
            PreviewEdit.Version pinned;
            if (!PreviewEdit.IsLocalHandle(copy.Pin, source, out pinned) || !pinned.Equals(version)) throw new IOException();
            data["playbackPending"] = true;
            ((Dictionary<string,object>)data["media"]).Remove("asset"); // No playable reference in prepareFirst.
            if (duration != 0) data["videoFrame"] = true;
            OfferSessionParts(data, "media", new[] { "media-playback" });
            mediaParts = copy;
        }
        finally { if (mediaParts != copy) copy.Dispose(); }
    }

    private static bool VerifyPlayback(FileStream source, string digest, Func<bool> current)
    {
        // Hash the read-locked copy, not the removable drive a second time.
        // Bounded chunks let replacement/close preempt verification as well.
        using (var hash = new SHA256Cng())
        {
            var buffer = new byte[256 * 1024];
            int n;
            while ((n = source.Read(buffer, 0, buffer.Length)) > 0)
            {
                if (!current()) return false;
                hash.TransformBlock(buffer, 0, n, null, 0);
            }
            hash.TransformFinalBlock(buffer, 0, 0);
            return current() && String.Equals(digest, BitConverter.ToString(hash.Hash).Replace("-", ""), StringComparison.OrdinalIgnoreCase);
        }
    }

    private object RequestMediaPart(string operation, int index, Func<bool> current)
    {
        var copy = mediaParts;
        if (copy == null || index != 0 || operation != "media-playback" || !current()) return null;
        var reply = new { asset = Path.GetFileName(copy.Target) };
        if (playbackLease != null) return reply;
        if (copy.Pin == null) return null; // A terminal failure released the source.
        var temp = Path.Combine(directory, "media-playback.copy");
        FileStream verified = null;
        bool moved = false;
        try
        {
            string digest = MediaWorker.CopyPlaybackDigest(copy.Worker, copy.Source, temp, current);
            if (digest == null || !current()) return null;
            using (var scratch = PreviewLinkedFile.OpenLocal(temp, FileAccess.Read, FileShare.Read | FileShare.Delete))
            {
                PreviewEdit.Version staged;
                if (!PreviewEdit.IsLocalHandle(scratch, temp, out staged) || staged.Links != 1 ||
                    staged.Length != copy.Length || !VerifyPlayback(scratch, digest, current)) return null;
                File.Move(temp, copy.Target); // No overwrite; only verified bytes acquire the final name.
                moved = true;
                verified = PreviewLinkedFile.OpenLocal(copy.Target, FileAccess.Read, FileShare.Read);
                PreviewEdit.Version final;
                if (!PreviewEdit.IsLocalHandle(verified, copy.Target, out final) || !final.Equals(staged) || !current()) return null;
            }
            playbackAsset = copy.Target;
            playbackLease = verified;
            verified = null;
            if (copy.Duration > 0) videoFrame = new VideoFrameSession { Worker = copy.Worker, Duration = copy.Duration };
            copy.Dispose(); // The original can now change independently of the pinned playback copy.
            return reply;
        }
        catch (CryptographicException) { return null; }
        finally
        {
            if (verified != null) verified.Dispose();
            if (playbackLease == null && current()) copy.Dispose();
            if (moved && playbackLease == null) File.Delete(copy.Target);
            File.Delete(temp);
        }
    }

    // Called once the generic lane is joined: no live worker or file handles
    // can race request directory cleanup.
    private void CloseMediaParts()
    {
        if (mediaParts != null) { mediaParts.Dispose(); mediaParts = null; }
        if (mediaCoverLease != null) { mediaCoverLease.Dispose(); mediaCoverLease = null; }
    }
}
