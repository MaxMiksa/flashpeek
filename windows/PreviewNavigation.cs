using System;
using System.IO;
using System.Runtime.InteropServices;
using System.Web.Script.Serialization;

internal sealed partial class PreviewRequest
{
    internal static object Neighbors(string source)
    {
        string previous = null, next = null;
        string parent = Path.GetDirectoryName(source);
        if (parent != null && IsLocalPath(source))
        {
            using (PreviewOverview.PinParents(source))
                foreach (var item in new DirectoryInfo(parent).EnumerateFileSystemInfos())
                {
                    if ((item.Attributes & (FileAttributes.Hidden | FileAttributes.System |
                        FileAttributes.Device | FileAttributes.ReparsePoint | Cloud)) != 0) continue;
                    var ext = item.Extension.TrimStart('.').ToLowerInvariant();
                    if (!(item is DirectoryInfo) && !TextExtensions.Contains(ext) && !TextNames.Contains(item.Name) &&
                        MediaWorker.Mode(ext) == null && MediaWorker.PlaybackKind(ext) == null &&
                        !PreviewOffice.Supports(ext) && !PreviewOverview.IsArchive(ext)) continue;
                    int order = CompareNames(item.Name, Path.GetFileName(source));
                    if (order < 0 && (previous == null || CompareNames(item.Name, Path.GetFileName(previous)) > 0)) previous = item.FullName;
                    if (order > 0 && (next == null || CompareNames(item.Name, Path.GetFileName(next)) < 0)) next = item.FullName;
                }
        }
        return new { previous, next };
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
