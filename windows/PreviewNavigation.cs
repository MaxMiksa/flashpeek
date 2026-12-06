using System;
using System.Collections.Generic;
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

    private const FileAttributes NavigationSkip = FileAttributes.Hidden | FileAttributes.System |
        FileAttributes.Device | FileAttributes.ReparsePoint | Cloud;
    private const int NeighborDirectoryLimit = 2, NeighborEntryLimit = 20000, NeighborTtlMs = 5000;
    private static readonly List<NeighborIndex> neighborIndexes = new List<NeighborIndex>(NeighborDirectoryLimit);
    private static Timer neighborExpiry;

    // Only file-to-file paging uses this index: one fixed filter and CompareNames
    // order. CLI --neighbors can also include directories and stays a one-pass scan.
    private sealed class NeighborIndex
    {
        internal readonly string Directory;
        internal readonly DateTime Modified;
        internal readonly long Expires;
        internal readonly List<string> Names;
        internal readonly Dictionary<string, int> Positions;

        internal NeighborIndex(string directory, DateTime modified, List<string> names)
        {
            Directory = directory;
            Modified = modified;
            Expires = Stopwatch.GetTimestamp() + NeighborTtlMs * Stopwatch.Frequency / 1000;
            Names = names;
            Positions = new Dictionary<string, int>(names.Count, StringComparer.Ordinal);
            for (int i = 0; i < names.Count; ++i) Positions.Add(names[i], i);
        }
    }

    private static void ExpireNeighborIndexes()
    {
        // Caller holds the cache lock. Stop the timer entirely when there is
        // no index left; it must release entries even with no further paging.
        long now = Stopwatch.GetTimestamp(), next = long.MaxValue;
        for (int i = neighborIndexes.Count - 1; i >= 0; --i)
        {
            long expires = neighborIndexes[i].Expires;
            if (expires <= now) neighborIndexes.RemoveAt(i);
            else next = Math.Min(next, expires);
        }
        if (next == long.MaxValue)
        {
            if (neighborExpiry != null) neighborExpiry.Dispose();
            neighborExpiry = null;
        }
        else
        {
            if (neighborExpiry == null) neighborExpiry = new Timer(_ => {
                lock (neighborIndexes) ExpireNeighborIndexes();
            });
            neighborExpiry.Change((int)Math.Ceiling((next - now) * 1000.0 / Stopwatch.Frequency), Timeout.Infinite);
        }
    }

    private static NeighborIndex GetNeighborIndex(string directory, DateTime modified)
    {
        lock (neighborIndexes)
        {
            ExpireNeighborIndexes();
            int i = neighborIndexes.FindIndex(index => index.Directory == directory);
            if (i < 0) return null;
            var hit = neighborIndexes[i];
            neighborIndexes.RemoveAt(i);
            if (hit.Modified != modified) return null;
            neighborIndexes.Add(hit);
            return hit;
        }
    }

    private static void RememberNeighbors(NeighborIndex index)
    {
        lock (neighborIndexes)
        {
            neighborIndexes.RemoveAll(old => old.Directory == index.Directory);
            int entries = index.Names.Count;
            foreach (var old in neighborIndexes) entries += old.Names.Count;
            while (neighborIndexes.Count >= NeighborDirectoryLimit || entries > NeighborEntryLimit)
            {
                entries -= neighborIndexes[0].Names.Count;
                neighborIndexes.RemoveAt(0);
            }
            neighborIndexes.Add(index);
            ExpireNeighborIndexes();
        }
    }

    private static bool StillNeighbor(string directory, string name)
    {
        if (name == null) return true;
        try
        {
            return (File.GetAttributes(Path.Combine(directory, name)) & (NavigationSkip | FileAttributes.Directory)) == 0;
        }
        catch (IOException) { return false; }
        catch (UnauthorizedAccessException) { return false; }
    }

    private static AdjacentFiles EnumerateNeighbors(string source, string directory, Func<bool> current, bool filesOnly,
        bool useIndex = false)
    {
        string parent = Path.GetDirectoryName(source), name = Path.GetFileName(source);
        if (current != null && !current()) return null;
        DateTime modified = default(DateTime);
        List<string> names = null;
        if (useIndex)
        {
            // Keep exact casing: distinct paths can coexist in case-sensitive directories.
            directory = Path.GetFullPath(directory);
            modified = Directory.GetLastWriteTimeUtc(directory);
            var hit = GetNeighborIndex(directory, modified);
            if (hit != null)
            {
                int position;
                if (hit.Positions.TryGetValue(name, out position))
                {
                    string previous = position == 0 ? null : hit.Names[position - 1];
                    string next = position == hit.Names.Count - 1 ? null : hit.Names[position + 1];
                    if ((previous == null || CompareNames(previous, name) < 0) &&
                        (next == null || CompareNames(next, name) > 0) &&
                        StillNeighbor(directory, previous) && StillNeighbor(directory, next))
                        return FinishNeighbors(parent, previous, next, current);
                }
                lock (neighborIndexes)
                    if (neighborIndexes.Remove(hit)) ExpireNeighborIndexes();
            }
            names = new List<string>();
        }
        string previousName = null, nextName = null;
        int scanned = 0;
        foreach (var item in new DirectoryInfo(directory).EnumerateFileSystemInfos())
        {
            if ((++scanned & 127) == 0 && current != null && !current()) return null;
            if ((item.Attributes & NavigationSkip) != 0) continue;
            if (filesOnly && item is DirectoryInfo) continue;
            var ext = item.Extension.TrimStart('.').ToLowerInvariant();
            if (!(item is DirectoryInfo) && !TextExtensions.Contains(ext) && !TextNames.Contains(item.Name) &&
                !IsGraphviz(ext) &&
                MediaWorker.Mode(ext) == null && MediaWorker.PlaybackKind(ext) == null &&
                !PreviewOffice.Supports(ext) && !PreviewOverview.IsArchive(ext)) continue;
            string candidate = item.Name;
            if (names != null)
            {
                if (names.Count == NeighborEntryLimit) names = null; // Wide directories still get a bounded one-pass scan.
                else names.Add(candidate);
            }
            int order = CompareNames(candidate, name);
            if (order < 0 && (previousName == null || CompareNames(candidate, previousName) > 0))
                previousName = candidate;
            if (order > 0 && (nextName == null || CompareNames(candidate, nextName) < 0))
                nextName = candidate;
        }
        if (current != null && !current()) return null;
        if (names != null && Directory.GetLastWriteTimeUtc(directory) == modified)
        {
            names.Sort(CompareNames);
            if (current != null && !current()) return null;
            RememberNeighbors(new NeighborIndex(directory, modified, names));
        }
        return FinishNeighbors(parent, previousName, nextName, current);
    }

    private static AdjacentFiles FinishNeighbors(string parent, string previous, string next, Func<bool> current)
    {
        if (current != null && !current()) return null;
        return new AdjacentFiles {
            previous = previous == null ? null : Path.Combine(parent, previous),
            next = next == null ? null : Path.Combine(parent, next)
        };
    }

    private AdjacentFiles FindAdjacent(Func<bool> scanning, Func<bool> staging, PreviewLinkedFile.DirectoryLease linked)
    {
        string parent = Path.GetDirectoryName(Original);
        if (parent == null) return new AdjacentFiles();
        try
        {
            if (!staging()) return null;
            using (linked == null ? PreviewOverview.PinParents(Original) : null)
            {
                var adjacent = EnumerateNeighbors(Original, linked == null ? parent : linked.Identity.Path,
                    scanning, filesOnly: true, useIndex: true);
                return staging() ? adjacent : null;
            }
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
