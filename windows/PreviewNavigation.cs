using System;
using System.Diagnostics;
using System.IO;
using System.Runtime.InteropServices;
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
