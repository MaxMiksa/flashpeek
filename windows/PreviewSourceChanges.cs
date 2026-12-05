using System;
using System.ComponentModel;
using System.IO;
using System.Threading;
using System.Web.Script.Serialization;

internal sealed partial class PreviewRequest
{
    private PreviewEdit.Version? sourceVersion, noticedSourceVersion;
    private PreviewLinkedFile.Identity linkedSource;
    private string SourceWatchPath { get { return linkedSource == null ? Original : linkedSource.Path; } }
    private bool sourceUnavailable;
    private long sourceChangeRevision;
    private SourceWatch sourceWatch;

    private void StartSourceWatch(Action wake)
    {
        StopSourceWatch();
        if (canReloadSource) sourceWatch = new SourceWatch(SourceWatchPath, wake);
    }

    private void StopSourceWatch()
    {
        if (sourceWatch == null) return;
        sourceWatch.Dispose();
        sourceWatch = null;
    }

    private PreviewEdit.Version? ReadSourceVersion()
    {
        try
        {
            if (linkedSource != null)
            {
                using (var linked = PreviewLinkedFile.TryOpen(Original, linkedSource))
                    return linked == null ? (PreviewEdit.Version?)null : linked.Version;
            }
            using (PreviewOverview.PinParents(Original))
            {
                if ((File.GetAttributes(Original) & (Cloud | NonFile | FileAttributes.ReparsePoint)) != 0) return null;
                using (var safe = PreviewLinkedFile.OpenLocal(Original, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                {
                    PreviewEdit.Version version;
                    return PreviewEdit.IsLocalHandle(safe, Original, out version) ? version : (PreviewEdit.Version?)null;
                }
            }
        }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
        catch (Win32Exception) { return null; }
    }

    internal void CheckSourceChange()
    {
        if (sourceWatch == null || !Has("ready") || Finished() || !sourceWatch.Take()) return;
        var version = ReadSourceVersion();
        bool unavailable = !version.HasValue;
        if (unavailable && !Directory.Exists(Path.GetDirectoryName(SourceWatchPath))) sourceWatch.ResetDirectory();
        var last = noticedSourceVersion ?? sourceVersion.Value;
        if (unavailable ? sourceUnavailable : !sourceUnavailable && version.Value.Equals(last)) return;
        try
        {
            using (PreviewOverview.PinParents(directory))
            using (PreviewOverview.Pin(directory))
            {
                if (Finished()) return;
                string result = Path.Combine(directory, "source-change-result.json"), temp = Path.ChangeExtension(result, ".tmp");
                File.Delete(temp);
                var payload = new JavaScriptSerializer().Serialize(new {
                    revision = sourceChangeRevision + 1, status = unavailable ? "unavailable" : "changed"
                });
                using (var stream = new FileStream(temp, FileMode.CreateNew, FileAccess.Write, FileShare.None))
                using (var writer = new StreamWriter(stream, Utf8)) writer.Write(payload);
                if (File.Exists(result)) File.Replace(temp, result, null);
                else File.Move(temp, result);
                sourceChangeRevision++;
                sourceUnavailable = unavailable;
                noticedSourceVersion = version;
            }
        }
        catch (IOException) { /* A busy result is retried on the next notification or sparse check. */ }
        catch (UnauthorizedAccessException) { /* The staging directory is no longer usable. */ }
    }

    private sealed class SourceWatch : IDisposable
    {
        private const int Debounce = 180, Revalidate = 15000;
        private readonly object gate = new object();
        private readonly Action wake;
        private readonly string path;
        private readonly Timer timer;
        private FileSystemWatcher directory;
        private bool stopped, queued, ready, staleDirectory;

        internal SourceWatch(string path, Action wake)
        {
            this.path = path;
            this.wake = wake;
            timer = new Timer(OnTimer, null, Timeout.Infinite, Timeout.Infinite);
            ArmDirectory();
            Queue(); // Catch changes between staging the snapshot and installing the watcher.
        }

        private void ArmDirectory()
        {
            if (directory != null) return;
            try
            {
                using (PreviewOverview.PinParents(path))
                {
                    directory = new FileSystemWatcher(Path.GetDirectoryName(path), Path.GetFileName(path)) {
                        NotifyFilter = NotifyFilters.FileName | NotifyFilters.LastWrite | NotifyFilters.Size |
                            NotifyFilters.Attributes | NotifyFilters.Security | NotifyFilters.CreationTime
                    };
                    directory.Changed += (sender, entry) => Queue();
                    directory.Created += (sender, entry) => Queue();
                    directory.Deleted += (sender, entry) => Queue();
                    directory.Renamed += (sender, entry) => Queue();
                    directory.Error += (sender, entry) => {
                        lock (gate) staleDirectory = true;
                        Queue();
                    };
                    directory.EnableRaisingEvents = true;
                }
            }
            catch (IOException) { ResetDirectory(); }
            catch (UnauthorizedAccessException) { ResetDirectory(); }
            catch (Win32Exception) { ResetDirectory(); }
            catch (ArgumentException) { ResetDirectory(); }
        }

        internal void ResetDirectory()
        {
            if (directory != null) { directory.Dispose(); directory = null; }
        }

        private void Queue()
        {
            lock (gate)
            {
                if (stopped || queued) return;
                queued = true;
                timer.Change(Debounce, Timeout.Infinite);
            }
        }

        private void OnTimer(object ignored)
        {
            lock (gate)
            {
                if (stopped) return;
                queued = false;
                ready = true;
                // Covers ancestor renames, a lost buffer and linked-path retargeting.
                timer.Change(Revalidate, Timeout.Infinite);
                wake();
            }
        }

        internal bool Take()
        {
            bool reset;
            lock (gate)
            {
                if (!ready) return false;
                ready = false;
                reset = staleDirectory;
                staleDirectory = false;
            }
            if (reset) ResetDirectory();
            ArmDirectory();
            return true;
        }

        public void Dispose()
        {
            lock (gate) { stopped = true; timer.Dispose(); }
            ResetDirectory();
        }
    }
}
