using System;
using System.Collections.Generic;
using System.ComponentModel;
using System.Diagnostics;
using System.IO;
using System.Text.RegularExpressions;
using System.Threading;

internal sealed partial class PreviewRequest
{
    private static int childServices;
    internal static bool HasChildServices { get { return Volatile.Read(ref childServices) != 0; } }
    internal static event Action ChildServicesDrained;
    private static void ReleaseChildService()
    {
        if (Interlocked.Decrement(ref childServices) != 0) return;
        var notify = ChildServicesDrained;
        if (notify != null) notify();
    }

    private string childKind, childWorker;
    private long childRevision;
    private ChildLaunch pendingChild;

    private void OfferChildWindow(Dictionary<string, object> data, string ext, string worker)
    {
        if (folderLease != null) childKind = "folder";
        else if ((ext == "md" || ext == "markdown") && data.ContainsKey("body") && !data.ContainsKey("textPaging") &&
            sourceVersion.HasValue)
            childKind = "markdown";
        if (childKind == null) return;
        childWorker = worker;
        data["childWindow"] = childKind;
    }

    // This is a grant to preview a referenced local item, not a shell open or a
    // path supplied by the host. Resolve only within the source document's tree.
    internal static string MarkdownChildPath(string source, string body, string href, string linkedRoot = null)
    {
        if (String.IsNullOrEmpty(href) || href.Length > 2048 || href[0] == '#' || href[0] == '?' ||
            href.Trim() != href || Array.Exists(href.ToCharArray(), Char.IsControl)) return null;
        string raw = href.Split('#', '?')[0];
        if (raw.Length == 0 || raw.StartsWith("//", StringComparison.Ordinal) || raw.StartsWith("\\", StringComparison.Ordinal)) return null;
        // Require a destination in the broker's own immutable Markdown projection.
        // Also accept the encoder's spelling of spaces/Unicode in angle-bracket destinations.
        string literal = Uri.UnescapeDataString(href);
        string dest = "(?:" + Regex.Escape(href) + "|" + Regex.Escape(literal) + ")";
        if (!Regex.IsMatch(body, @"(?:\]\(\s*|^ {0,3}\[[^\]\r\n]+\]:[ \t]*)(?:<" + dest + ">|" + dest +
            @"(?=[\s)]|$))", RegexOptions.Multiline, TimeSpan.FromMilliseconds(100))) return null;
        string decoded = Uri.UnescapeDataString(raw);
        if (raw.StartsWith("file:///", StringComparison.OrdinalIgnoreCase)) decoded = decoded.Substring(8);
        string path = decoded.Replace('/', '\\');
        bool drive = Regex.IsMatch(path, @"^[A-Za-z]:\\");
        if (linkedRoot != null && drive) return null;
        if (!drive && (raw.StartsWith("file:", StringComparison.OrdinalIgnoreCase) || path.StartsWith(@"\", StringComparison.Ordinal) || path.Contains(":"))) return null;
        string parts = drive ? path.Substring(3) : path;
        foreach (string segment in parts.Split('\\'))
            if (segment != "." && segment != ".." && !SafeEntryName(segment)) return null;
        string parent = Path.GetDirectoryName(source);
        string target = Path.GetFullPath(drive ? path : Path.Combine(parent, path));
        string prefix = (linkedRoot ?? parent).TrimEnd('\\') + @"\";
        return target.StartsWith(prefix, StringComparison.Ordinal) && !String.Equals(source,target,StringComparison.OrdinalIgnoreCase)
            && IsLocalPath(target) ? target : null;
    }

    // A foreground thread keeps the child service alive even when a CLI parent
    // closes. It never touches the parent's request, watcher, cache or draft.
    private sealed class ChildLaunch
    {
        internal volatile int Result;
        internal uint RunnerPid;
        internal void Start(PreviewRequest child, string worker, Action wake)
        {
            var thread = new Thread(() => {
                Process early = null;
                try
                {
                    PreviewCli.ServePrepared(ref child, ref early, Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "FlashPeek.exe"),
                        worker, () => { RunnerPid = child.IsolatedPid(); Result = 1; if (wake != null) wake(); wake = null; });
                }
                // The CLR terminates the entire broker on an unhandled thread
                // exception. A failed child must not take down its parent editor.
                catch (Exception e) { Trace.TraceWarning("Child preview failed: {0}", e.GetType().Name); }
                finally
                {
                    if (Result == 0) { Result = -1; if (wake != null) wake(); }
                    if (early != null) early.Dispose();
                    try { child.Dispose(); } finally { ReleaseChildService(); }
                }
            });
            thread.SetApartmentState(ApartmentState.STA);
            Interlocked.Increment(ref childServices);
            try { thread.Start(); } catch { ReleaseChildService(); throw; }
        }
    }

    private static bool ChildError(Exception e)
    {
        return e is IOException || e is UnauthorizedAccessException || e is ArgumentException || e is TimeoutException ||
            e is InvalidDataException || e is NotSupportedException || e is Win32Exception || e is InvalidOperationException ||
            e is System.Runtime.InteropServices.COMException;
    }

    private void CheckChildWindow(Func<bool> current)
    {
        if (childKind == null) return;
        if (pendingChild == null && !Has("child-open.json")) return;
        if (!current() || !LiveSession()) return;
        using (PreviewOverview.PinParents(directory))
        using (PreviewOverview.Pin(directory))
        {
            if (pendingChild == null)
            {
                long revision;
                var cmd = TakeCommand(Path.Combine(directory, "child-open.json"), out revision, 16 * 1024);
                if (cmd == null || revision <= childRevision) return;
                childRevision = revision;
                PreviewRequest child = null;
                pendingChild = new ChildLaunch();
                try
                {
                    var clock = Stopwatch.StartNew();
                    long nextLivenessCheck = 0;
                    bool live = true;
                    Func<bool> active = () => {
                        long elapsed = clock.ElapsedMilliseconds;
                        if (!current() || !live || elapsed >= 8000) return false;
                        // A decoder or folder scan can call this once per row.
                        if (elapsed >= nextLivenessCheck) { live = LiveSession(); nextLivenessCheck = elapsed + 50; }
                        return live;
                    };
                    child = StageChildWindow(cmd, active);
                    if (child == null || !active() || !LiveSession()) throw new IOException();
                    pendingChild.Start(child, childWorker, sessionWake);
                    child = null; // transferred to the independent service
                }
                catch (Exception e) { if (!ChildError(e)) throw; pendingChild.Result = -1; }
                finally
                {
                    if (child != null) child.Dispose();
                }
            }
            int result = pendingChild.Result;
            if (result == 0) return;
            PublishOperation("child-open", new { revision = childRevision, status = result > 0 ? "opened" : "failed", runnerPid = pendingChild.RunnerPid });
            pendingChild = null;
        }
    }

    internal PreviewRequest StageChildWindow(Dictionary<string, object> cmd, Func<bool> active)
    {
        if (!active() || childKind == null) return null;
        object indexValue, value;
        int index = cmd.TryGetValue("index", out indexValue) && indexValue is int ? (int)indexValue : -1;
        if (childKind == "folder" && cmd.Count == 3 && index >= 0 && cmd.TryGetValue("name", out value))
        {
            var name = value as string;
            if (!SafeEntryName(name) || name.Contains("/")) return null;
            using (PreviewOverview.PinParents(Original))
            using (var folder = PreviewOverview.Pin(Original))
            {
                if (!folderLease.MatchesRow(PreviewOverview.DirectoryIdentity(folder), index, name, active)) return null;
                return StageLocalChild(Path.Combine(Original, name), active);
            }
        }
        else if (childKind == "markdown" && cmd.Count == 2 && cmd.TryGetValue("href", out value) && value is string)
        {
            // Read the bounded projection only on click. Do not retain another
            // Markdown body or link index for the lifetime of every window.
            string verified;
            var scope = linkedSource == null ? null : linkedSource.Parent;
            using (scope == null ? PreviewOverview.PinParents(Original) : null)
            using (var snapshot = OpenSnapshot(sourceVersion.Value, out verified))
            {
                var stream = scope == null ? (FileStream)snapshot : ((PreviewLinkedFile)snapshot).Stream;
                var projection = new Dictionary<string, object>();
                PreviewEdit unusedEdit;
                TextSession unusedPaging;
                if (stream.Length > PreviewEdit.TextLimit || !ReadText(stream, stream.Length, Original, "md", null,
                    true, false, false, sourceVersion.Value, projection, out unusedEdit, out unusedPaging)) return null;
                string path = MarkdownChildPath(Original, (string)projection["body"], (string)value,
                    scope == null ? null : scope.Root);
                return path == null ? null : StageLocalChild(path, active, scope);
            }
        }
        return null;
    }

    private PreviewRequest StageLocalChild(string path, Func<bool> active, PreviewLinkedFile.DirectoryIdentity scope = null)
    {
        PreviewRequest child;
        using (scope == null ? PreviewOverview.PinParents(path) : null)
        {
            if (scope == null && (File.GetAttributes(path) & (Cloud | FileAttributes.ReparsePoint | FileAttributes.Device)) != 0)
                return null;
            child = Stage(path, Path.GetDirectoryName(directory), childWorker, current: active,
                readOnly: readOnlyRequested || scope != null, language: (bool)metadata["zh"] ? "zh" : "en",
                strictAccess: true, cliActions: cliActionsRequested, sessionParts: true, linkedScope: scope);
        }
        if (child != null) { child.ForceNewWindow = true; child.NestedWindow = true; }
        return child;
    }
}
