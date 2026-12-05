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
        string parent = Path.GetDirectoryName(source);
        if (parent == null || !IsLocalPath(source)) return new AdjacentFiles();
        if (PreviewEdit.IsRedirected(parent))
        {
            using (var linked = PreviewLinkedFile.TryOpenDirectory(parent))
            {
                if (linked == null) throw new IOException("Directory is not available for local enumeration.");
                return EnumerateNeighbors(source, linked.Identity.Path, current, filesOnly: true);
            }
        }
        using (PreviewOverview.PinParents(source))
            return EnumerateNeighbors(source, parent, current, filesOnly);
    }

    private static AdjacentFiles EnumerateNeighbors(string source, string directory, Func<bool> current, bool filesOnly)
    {
        var neighbors = new AdjacentFiles();
        string parent = Path.GetDirectoryName(source), name = Path.GetFileName(source);
        string previousName = null, nextName = null;
        foreach (var item in new DirectoryInfo(directory).EnumerateFileSystemInfos())
        {
            if (current != null && !current()) return null;
            if ((item.Attributes & (FileAttributes.Hidden | FileAttributes.System |
                FileAttributes.Device | FileAttributes.ReparsePoint | Cloud)) != 0) continue;
            if (filesOnly && item is DirectoryInfo) continue;
            var ext = item.Extension.TrimStart('.').ToLowerInvariant();
            if (!(item is DirectoryInfo) && !TextExtensions.Contains(ext) && !TextNames.Contains(item.Name) &&
                !IsGraphviz(ext) &&
                MediaWorker.Mode(ext) == null && MediaWorker.PlaybackKind(ext) == null &&
                !PreviewOffice.Supports(ext) && !PreviewOverview.IsArchive(ext)) continue;
            int order = CompareNames(item.Name, name);
            if (order < 0 && (previousName == null || CompareNames(item.Name, previousName) > 0))
            { previousName = item.Name; neighbors.previous = Path.Combine(parent, item.Name); }
            if (order > 0 && (nextName == null || CompareNames(item.Name, nextName) < 0))
            { nextName = item.Name; neighbors.next = Path.Combine(parent, item.Name); }
        }
        return neighbors;
    }

    private AdjacentFiles FindAdjacent(Func<bool> current, PreviewLinkedFile.DirectoryLease linked)
    {
        string parent = Path.GetDirectoryName(Original);
        if (parent == null) return new AdjacentFiles();
        var clock = Stopwatch.StartNew();
        try
        {
            using (linked == null ? PreviewOverview.PinParents(Original) : null)
                return EnumerateNeighbors(Original, linked == null ? parent : linked.Identity.Path,
                    () => current() && clock.ElapsedMilliseconds < 200, filesOnly: true);
        }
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

    private void StageFolder(string source, System.Collections.Generic.Dictionary<string, object> data, Func<bool> current)
    {
        var serializer = new JavaScriptSerializer();
        StreamWriter writer = null;
        int inPage = 0;
        try
        {
            var overview = PreviewOverview.Folder(source, directory, current, row => {
                if (writer == null)
                {
                    int page = folderPageCount + 2;
                    var stream = new FileStream(Path.Combine(directory, FolderPagePrefix + page + ".json"),
                        FileMode.CreateNew, FileAccess.Write, FileShare.None);
                    ++folderPageCount;
                    writer = new StreamWriter(stream, Utf8);
                    writer.Write('[');
                }
                if (inPage++ != 0) writer.Write(',');
                WriteFolderRow(writer, serializer, row);
                if (inPage == PreviewOverview.RowLimit)
                {
                    writer.Write(']'); writer.Dispose(); writer = null; inPage = 0;
                }
            });
            if (writer != null) writer.Write(']');
            if (folderPageCount > 0) data["folderPages"] = new { count = folderPageCount + 1, total = overview.TopCount };
            data["overview"] = overview;
        }
        finally { if (writer != null) writer.Dispose(); }
    }

    // Folder pages use the same v1 row shape as overview.entries. Only the
    // filename needs JSON escaping; avoid reflecting a Row and allocating a
    // JSON object/string per property for every entry in a wide directory.
    private static void WriteFolderRow(TextWriter writer, JavaScriptSerializer json, PreviewOverview.Row row)
    {
        writer.Write("{\"name\":");
        writer.Write(json.Serialize(row.name));
        writer.Write(row.directory ? ",\"directory\":true" : ",\"directory\":false");
        writer.Write(",\"encrypted\":false,\"size\":");
        writer.Write(row.size.ToString(System.Globalization.CultureInfo.InvariantCulture));
        writer.Write(",\"packed\":0,\"modified\":");
        writer.Write(row.modified.ToString(System.Globalization.CultureInfo.InvariantCulture));
        writer.Write(row.cloud ? ",\"cloud\":true" : ",\"cloud\":false");
        writer.Write(row.link ? ",\"link\":true" : ",\"link\":false");
        writer.Write(row.partial ? ",\"partial\":true" : ",\"partial\":false");
        writer.Write(",\"extractable\":false,\"sizeKnown\":null}");
    }

    [DllImport("shlwapi.dll", CharSet = CharSet.Unicode, ExactSpelling = true)]
    private static extern int StrCmpLogicalW(string a, string b);
}
