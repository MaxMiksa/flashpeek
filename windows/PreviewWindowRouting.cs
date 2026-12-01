using System;
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Text;

internal sealed partial class PreviewRequest
{
    // The native launcher writes the owned runner's PID before resuming it.
    // Preserve that binding across in-window navigation and reload.
    internal bool ForceNewWindow { get; set; }
    internal bool NestedWindow { get; private set; }
    internal uint IsolatedPid() { return Has("isolated") ? ReadRunnerMarker(directory, "isolated") : 0; }

    internal void ResetRecycleLaunch()
    {
        bool isolated = IsolatedPid() != 0;
        using (PreviewOverview.PinParents(directory))
        using (PreviewOverview.Pin(directory))
        {
            File.Delete(Path.Combine(directory, "recycle"));
            if (isolated)
            {
                File.Delete(Path.Combine(directory, "isolated"));
                File.Delete(Path.Combine(directory, "pinned"));
            }
        }
        if (isolated) ForceNewWindow = true;
    }

    private void InheritWindow(PreviewRequest old)
    {
        NestedWindow = old.NestedWindow;
        uint pid = old.IsolatedPid();
        if (pid != 0) File.WriteAllText(Path.Combine(directory, "isolated"), pid.ToString(CultureInfo.InvariantCulture), Encoding.ASCII);
        // The pin belongs to the window, not the staged file. The viewer may
        // subsequently remove this marker to unpin the replacement.
        pid = ReadRunnerMarker(old.directory, "pinned");
        if (pid != 0) File.WriteAllText(Path.Combine(directory, "pinned"), pid.ToString(CultureInfo.InvariantCulture), Encoding.ASCII);
    }

    private static uint ReadRunnerMarker(string folder, string name)
    {
        try
        {
            using (PreviewOverview.PinParents(folder))
            using (PreviewOverview.Pin(folder))
            using (var file = PreviewLinkedFile.OpenLocal(Path.Combine(folder, name), FileAccess.Read, FileShare.Read | FileShare.Delete))
            {
                PreviewEdit.Version version;
                if (!PreviewEdit.IsLocalHandle(file, Path.Combine(folder, name), out version) || file.Length < 1 || file.Length > 10) return 0;
                var bytes = new byte[11];
                int count = Read(file, bytes);
                uint pid;
                return count > 0 && count <= 10 && uint.TryParse(Encoding.ASCII.GetString(bytes, 0, count),
                    NumberStyles.None, CultureInfo.InvariantCulture, out pid) && pid <= Int32.MaxValue ? pid : 0;
            }
        }
        catch (IOException) { return 0; }
        catch (UnauthorizedAccessException) { return 0; }
        catch (Win32Exception) { return 0; }
    }

    internal static Process OpenRunner(string executable, uint pid)
    {
        if (pid == 0 || pid > Int32.MaxValue) return null;
        Process process = null;
        try
        {
            process = Process.GetProcessById((int)pid);
            if (process.HasExited || !String.Equals(process.MainModule.FileName, executable, StringComparison.OrdinalIgnoreCase)) return null;
            var result = process;
            process = null;
            return result;
        }
        catch (ArgumentException) { return null; }
        catch (InvalidOperationException) { return null; }
        catch (Win32Exception) { return null; }
        finally { if (process != null) process.Dispose(); }
    }

    internal bool IsPinned()
    {
        return Has("pinned") && IsLiveRunnerMarker(directory, "pinned",
            Path.Combine(AppDomain.CurrentDomain.BaseDirectory, "FlashPeek.Runner.exe"));
    }

    private static bool IsLiveRunnerMarker(string folder, string name, string executable)
    {
        if (!File.Exists(Path.Combine(folder, name))) return false;
        using (var process = OpenRunner(executable, ReadRunnerMarker(folder, name)))
        {
            if (process == null) return false;
            try { return File.GetLastWriteTimeUtc(Path.Combine(folder, name)) >= process.StartTime.ToUniversalTime(); }
            catch (InvalidOperationException) { return false; }
            catch (Win32Exception) { return false; }
            catch (IOException) { return false; }
        }
    }

    internal static bool HasComparisonWindow(string executable, string roaming = null)
    {
        // NSH's normal single-instance launch can forward to an independent
        // window with the same app ID. In that situation, open a fresh runner
        // rather than allowing dispatch to choose the wrong window.
        foreach (bool cli in new[] { true, false })
        {
            try
            {
                var root = EnsureRoot(cli, roaming);
                foreach (var folder in Directory.EnumerateDirectories(root))
                {
                    Guid ignored;
                    if (!Guid.TryParseExact(Path.GetFileName(folder), "D", out ignored) ||
                        (File.GetAttributes(folder) & FileAttributes.ReparsePoint) != 0) continue;
                    // For pinned, honor only a presented, nonterminal snapshot.
                    // An isolated runner may still own NSH's mutex while closing.
                    if (IsLiveRunnerMarker(folder, "isolated", executable) ||
                        File.Exists(Path.Combine(folder, "presented")) &&
                        !File.Exists(Path.Combine(folder, "closed")) && !File.Exists(Path.Combine(folder, "cancelled")) &&
                        !File.Exists(Path.Combine(folder, "failed")) && !File.Exists(Path.Combine(folder, "open")) &&
                        !File.Exists(Path.Combine(folder, "locate")) && IsLiveRunnerMarker(folder, "pinned", executable))
                        return true;
                }
            }
            catch (IOException) { }
            catch (UnauthorizedAccessException) { }
        }
        return false;
    }
}
