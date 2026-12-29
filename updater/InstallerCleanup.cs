using System;
using System.ComponentModel;
using System.Diagnostics;
using System.Globalization;
using System.IO;
using System.Text;

internal static class InstallerCleanup
{
    private const string Prefix = "FlashPeek-Setup-";

    internal static void Sweep(string temp, DateTime now)
    {
        try
        {
            foreach (var file in Directory.EnumerateFiles(temp, Prefix + "*.exe"))
            {
                // Only our GUID-named packages. Leave other installers, links and active downloads alone.
                string name = Path.GetFileNameWithoutExtension(file);
                Guid id;
                if (name.Length != Prefix.Length + 32 || !Guid.TryParseExact(name.Substring(Prefix.Length), "N", out id)) continue;
                try
                {
                    if ((File.GetAttributes(file) & FileAttributes.ReparsePoint) == 0 &&
                        now - File.GetLastWriteTimeUtc(file) >= TimeSpan.FromMinutes(15)) TryDelete(file);
                }
                catch (IOException) { }
                catch (UnauthorizedAccessException) { }
            }
        }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }

    internal static void TryDelete(string path)
    {
        try { File.Delete(path); }
        catch (IOException) { }
        catch (UnauthorizedAccessException) { }
    }

    // A short-lived, detached inbox worker can wait for Setup without locking FlashPeekUpdater.exe.
    // Pass values as data, never as PowerShell source. Startup sweep covers a failed handoff or logoff.
    internal static void AfterSetup(int processId, string package, string hotkey)
    {
        const string command = @"
$setup = Get-Process -Id ([int]$env:FLASHPEEK_SETUP_PID) -ErrorAction SilentlyContinue
if ($setup -and !$setup.WaitForExit(3600000)) { exit }
for ($attempt = 0; $attempt -lt 20; $attempt++) {
    try { [IO.File]::Delete($env:FLASHPEEK_SETUP_PACKAGE); break } catch { Start-Sleep -Milliseconds 500 }
}
if ($env:FLASHPEEK_SETUP_RESTART_LISTENER -and [IO.File]::Exists($env:FLASHPEEK_SETUP_RESTART_LISTENER)) {
    & $env:FLASHPEEK_SETUP_RESTART_LISTENER --status
    if ($LASTEXITCODE -ne 0) { Start-Process -FilePath $env:FLASHPEEK_SETUP_RESTART_LISTENER }
}";
        try
        {
            var start = new ProcessStartInfo(Path.Combine(Environment.SystemDirectory, @"WindowsPowerShell\v1.0\powershell.exe"),
                "-NoLogo -NoProfile -NonInteractive -EncodedCommand " + Convert.ToBase64String(Encoding.Unicode.GetBytes(command))) {
                UseShellExecute = false, CreateNoWindow = true, WorkingDirectory = Environment.SystemDirectory
            };
            start.EnvironmentVariables["FLASHPEEK_SETUP_PID"] = processId.ToString(CultureInfo.InvariantCulture);
            start.EnvironmentVariables["FLASHPEEK_SETUP_PACKAGE"] = package;
            start.EnvironmentVariables["FLASHPEEK_SETUP_RESTART_LISTENER"] = hotkey ?? "";
            using (Process.Start(start)) { }
        }
        catch (Win32Exception) { }
    }
}
