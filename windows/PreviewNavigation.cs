using System;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
using System.Threading;
using System.Web.Script.Serialization;

internal sealed partial class PreviewRequest
{
    internal sealed class AdjacentFiles
    {
        public string previous, next;
    }

    internal static AdjacentFiles Neighbors(string source, Func<bool> current = null, bool filesOnly = false)
    {
        var neighbors = new AdjacentFiles();
        string parent = Path.GetDirectoryName(source);
        string name = Path.GetFileName(source), previousName = null, nextName = null;
        if (parent != null && IsLocalPath(source))
        {
            using (PreviewOverview.PinParents(source))
                foreach (var item in new DirectoryInfo(parent).EnumerateFileSystemInfos())
                {
                    if (current != null && !current()) return null;
                    if ((item.Attributes & (FileAttributes.Hidden | FileAttributes.System |
                        FileAttributes.Device | FileAttributes.ReparsePoint | Cloud)) != 0) continue;
                    if (filesOnly && item is DirectoryInfo) continue;
                    var ext = item.Extension.TrimStart('.').ToLowerInvariant();
                    if (!(item is DirectoryInfo) && !TextExtensions.Contains(ext) && !TextNames.Contains(item.Name) &&
                        MediaWorker.Mode(ext) == null && MediaWorker.PlaybackKind(ext) == null &&
                        !PreviewOffice.Supports(ext) && !PreviewOverview.IsArchive(ext)) continue;
                    int order = CompareNames(item.Name, name);
                    if (order < 0 && (previousName == null || CompareNames(item.Name, previousName) > 0))
                    { previousName = item.Name; neighbors.previous = item.FullName; }
                    if (order > 0 && (nextName == null || CompareNames(item.Name, nextName) < 0))
                    { nextName = item.Name; neighbors.next = item.FullName; }
                }
        }
        return neighbors;
    }

    private AdjacentFiles FindAdjacent(Func<bool> current)
    {
        var clock = Stopwatch.StartNew();
        try { return Neighbors(Original, () => current() && clock.ElapsedMilliseconds < 200, filesOnly: true); }
        catch (IOException) { return null; }
        catch (UnauthorizedAccessException) { return null; }
    }

    private static int CompareNames(string a, string b)
    {
        int natural = StrCmpLogicalW(a, b);
        return natural == 0 ? StringComparer.OrdinalIgnoreCase.Compare(a, b) : natural;
    }

    private string warmNext;
    private Timer warmTimer;
    private volatile bool warmCancelled;
    private readonly object warmIoGate = new object();
    private IntPtr warmIoThread;

    internal void WarmAdjacent()
    {
        string next = warmNext;
        if (next == null || warmCancelled || !LiveSession()) return;
        warmNext = null;
        // Only the OS page cache is warmed. Never retain file data or trust
        // this probe when the user actually navigates.
        warmTimer = new Timer(ignored => {
            var clock = Stopwatch.StartNew();
            Func<bool> current = () => !warmCancelled && clock.ElapsedMilliseconds < 25 && LiveSession();
            try
            {
                lock (warmIoGate)
                {
                    if (warmCancelled) return;
                    // CancelSynchronousIo needs THREAD_TERMINATE. This handle
                    // refers only to this callback's own thread, until it returns.
                    warmIoThread = OpenThread(1, false, GetCurrentThreadId());
                    if (warmIoThread == IntPtr.Zero) return;
                }
                using (var budget = new Timer(unused => CancelWarmIo(), null, 25, Timeout.Infinite))
                {
                    if (!current() || !IsLocalPath(next)) return;
                    using (PreviewOverview.PinParents(next))
                    {
                        if (!current() || (File.GetAttributes(next) & (Cloud | NonFile | FileAttributes.ReparsePoint)) != 0 ||
                            !current()) return;
                        using (var file = PreviewLinkedFile.OpenLocal(next, FileAccess.Read, FileShare.ReadWrite | FileShare.Delete))
                        {
                            PreviewEdit.Version version;
                            if (current() && PreviewEdit.IsLocalHandle(file, next, out version) && file.Length > 0 &&
                                file.Length <= 64 * 1024 && current())
                            {
                                int count = (int)Math.Min(file.Length, 4096);
                                file.Read(new byte[count], 0, count);
                            }
                        }
                    }
                }
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
            finally
            {
                lock (warmIoGate)
                {
                    if (warmIoThread != IntPtr.Zero) CloseWarmThread(warmIoThread);
                    warmIoThread = IntPtr.Zero;
                }
                var timer = Interlocked.Exchange(ref warmTimer, null);
                if (timer != null) timer.Dispose();
            }
        }, null, 150, Timeout.Infinite);
    }

    internal void CancelAdjacentWarmup()
    {
        warmCancelled = true;
        warmNext = null;
        var timer = Interlocked.Exchange(ref warmTimer, null);
        if (timer != null) timer.Dispose();
        CancelWarmIo();
    }

    private void CancelWarmIo()
    {
        lock (warmIoGate)
            if (warmIoThread != IntPtr.Zero) CancelSynchronousIo(warmIoThread);
    }

    [DllImport("kernel32.dll")] private static extern uint GetCurrentThreadId();
    [DllImport("kernel32.dll")] private static extern IntPtr OpenThread(uint access, bool inherit, uint id);
    [DllImport("kernel32.dll")] private static extern bool CancelSynchronousIo(IntPtr thread);
    [DllImport("kernel32.dll", EntryPoint = "CloseHandle")] private static extern bool CloseWarmThread(IntPtr thread);

    private int folderPageCount;
    private const string FolderPagePrefix = "folder-page-";

    private void StageFolderPages(PreviewOverview.Summary overview, System.Collections.Generic.Dictionary<string, object> data, Func<bool> current)
    {
        if (overview.TopEntries.Count <= PreviewOverview.RowLimit) return;
        var serializer = new JavaScriptSerializer();
        // Page 1 is the original overview.entries; pages on disk start at 2.
        for (int at = PreviewOverview.RowLimit; at < overview.TopEntries.Count; at += PreviewOverview.RowLimit)
        {
            if (!current()) throw new TimeoutException();
            int page = ++folderPageCount + 1;
            using (var stream = new FileStream(Path.Combine(directory, FolderPagePrefix + page + ".json"), FileMode.CreateNew, FileAccess.Write))
            using (var writer = new StreamWriter(stream, Utf8))
                writer.Write(serializer.Serialize(overview.TopEntries.GetRange(at, Math.Min(PreviewOverview.RowLimit, overview.TopEntries.Count - at))));
        }
        data["folderPages"] = new { count = folderPageCount + 1, total = overview.TopEntries.Count };
    }

    [DllImport("shlwapi.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern int StrCmpLogicalW(string a, string b);
}
