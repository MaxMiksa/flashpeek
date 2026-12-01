param([Parameter(Mandatory)][string]$PackageDir, [switch]$WithViewer)
$ErrorActionPreference = 'Stop'
# Exercise both actual launchers, the CLR broker, and its long-lived edit worker.
# By default substitute only the renderer. Interactive acceptance uses an isolated
# window plus --new-window; never issue a global --close or stop another installation.
$tempBase = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$fixture = Join-Path $tempBase ('flashpeek-cli-pipes-' + [Guid]::NewGuid().ToString('N'))
[void][IO.Directory]::CreateDirectory($fixture)
try {
    $entryDir = $fixture
    if ($WithViewer) {
        # Launch in place so NSH doesn't register a disposable executable for
        # its file association. Match a unique document before any dismissal.
        $entryDir = (Resolve-Path -LiteralPath $PackageDir).Path
    }
    $runner = Join-Path $entryDir 'FlashPeek.Runner.exe'
    if (!$WithViewer) {
        foreach ($name in 'FlashPeek.exe','FlashPeekRequestHost.exe') {
            Copy-Item -LiteralPath (Join-Path $PackageDir $name) -Destination $fixture
        }
        $source = Join-Path $fixture 'Probe.cs'
        @'
using System;
using System.IO;
using System.Diagnostics;
using System.Threading;
internal static class Probe {
    static int Main(string[] args) {
        if (args.Length != 1) return 2;
        string session = Path.GetDirectoryName(args[0]), test = AppDomain.CurrentDomain.BaseDirectory;
        // Bind this headless stand-in by the same exact-executable PID check as a comparison viewer.
        File.WriteAllText(Path.Combine(session, "isolated"), Process.GetCurrentProcess().Id.ToString());
        File.WriteAllText(Path.Combine(session, "ready"), "");
        File.WriteAllText(Path.Combine(test, "started.tmp"), session);
        File.Move(Path.Combine(test, "started.tmp"), Path.Combine(test, "started"));
        try {
            var timer = Stopwatch.StartNew();
            while (!File.Exists(Path.Combine(test, "release")) && timer.ElapsedMilliseconds < 20000)
                Thread.Sleep(20);
        } finally { File.WriteAllText(Path.Combine(session, "closed"), ""); }
        return 0;
    }
}
'@ | Set-Content -LiteralPath $source
        & "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /nologo /target:winexe "/out:$runner" $source
        if ($LASTEXITCODE -ne 0) { throw 'Could not compile the headless runner probe.' }
    }
    $sources = [IO.Directory]::CreateDirectory((Join-Path $fixture 'sources')).FullName
    $target = Join-Path $sources ('pipe sample ' + [guid]::NewGuid().ToString('N') + '.txt')
    [IO.File]::WriteAllText($target, 'CLI pipe regression')
    $started = Join-Path $fixture 'started'
    $release = Join-Path $fixture 'release'
    $sessions = Join-Path ([Environment]::GetFolderPath('ApplicationData')) 'dev.flashpeek.windows\requests\cli\v2\sessions'
    function Close-TestViewer([string]$directory) {
        # MainWindowHandle may refer to the NSH IPC window. Address the exact
        # acknowledged session instead of guessing the foreground HWND.
        $close = [Diagnostics.ProcessStartInfo]::new((Join-Path $entryDir 'FlashPeek.exe'))
        $close.UseShellExecute = $false
        $close.ArgumentList.Add('--dismiss-preview=' + (Join-Path $directory 'request.previewreq'))
        $proc = [Diagnostics.Process]::Start($close)
        try { if (!$proc.WaitForExit(3500) -or $proc.ExitCode -ne 0) { throw 'Targeted viewer dismissal failed.' } }
        finally { $proc.Dispose() }
    }
    function Read-TestReceipt([string]$directory, [string]$name) {
        $receipt = Join-Path $directory $name
        $deadline = [Diagnostics.Stopwatch]::StartNew()
        while (!(Test-Path -LiteralPath $receipt) -and $deadline.ElapsedMilliseconds -lt 5000) { Start-Sleep -Milliseconds 25 }
        Get-Content -LiteralPath $receipt -Raw | ConvertFrom-Json
    }
    foreach ($waitMode in $false,$true) {
        $info = [Diagnostics.ProcessStartInfo]::new((Join-Path $entryDir 'FlashPeek.exe'), ('"{0}"' -f $target))
        if ($WithViewer) { $info.Arguments += ' --new-window' }
        if ($waitMode) { $info.Arguments += ' --wait --read-only' }
        $info.UseShellExecute = $false
        $info.CreateNoWindow = $true
        $info.RedirectStandardOutput = $info.RedirectStandardError = $true
        $launchedUtc = [DateTime]::UtcNow
        $cli = [Diagnostics.Process]::Start($info)
        $viewer = $session = $null
        try {
            $stdout = $cli.StandardOutput.ReadToEndAsync()
            $stderr = $cli.StandardError.ReadToEndAsync()
            $timer = [Diagnostics.Stopwatch]::StartNew()
            while (!$session -and $timer.ElapsedMilliseconds -lt 10000) {
                if ($WithViewer) {
                    foreach ($candidate in (Get-ChildItem -LiteralPath $sessions -Directory -ErrorAction SilentlyContinue)) {
                        if ($candidate.CreationTimeUtc -lt $launchedUtc -or
                            !(Test-Path -LiteralPath (Join-Path $candidate.FullName 'ready'))) { continue }
                        $marker = Get-Content -LiteralPath (Join-Path $candidate.FullName 'isolated') -ErrorAction SilentlyContinue
                        if ($marker -notmatch '^[1-9][0-9]*$') { continue }
                        $proc = Get-Process -Id ([int]$marker) -ErrorAction SilentlyContinue
                        if (!$proc -or $proc.Path -ne $runner) { continue }
                        $document = Get-Content -LiteralPath (Join-Path $candidate.FullName 'request.previewreq') -Raw | ConvertFrom-Json
                        if ($document.name -ceq [IO.Path]::GetFileName($target)) {
                            $session = $candidate.FullName; $viewer = $proc; break
                        }
                    }
                } elseif (Test-Path -LiteralPath $started) { $session = [IO.File]::ReadAllText($started) }
                if ($session -or ($cli.HasExited -and $cli.ExitCode -ne 0)) { break }
                Start-Sleep -Milliseconds 20
            }
            if (!$session) {
                if ($stderr.IsCompleted) { throw "Runner never acknowledged the request: $($stderr.Result)" }
                throw 'Runner never acknowledged the request.'
            }
            $document = Get-Content -LiteralPath (Join-Path $session 'request.previewreq') -Raw | ConvertFrom-Json
            if ($document.body -cne 'CLI pipe regression' -or $document.sourceChanges -ne $true -or
                $document.reloadable -ne $true -or !$document.navigable.next -or !$document.navigable.previous -or
                $null -ne $document.explorerSelection -or [bool]$document.editable -ne (!$waitMode) -or $document.saveMode) {
                throw "Unexpected CLI text capabilities (read-only=$waitMode)."
            }
            if ($waitMode) {
                if ($cli.WaitForExit(500)) { throw '--wait returned before the runner closed.' }
                if ($WithViewer) {
                    Close-TestViewer $session
                } else {
                    [IO.File]::WriteAllText($target, 'External replacement text')
                    $change = Read-TestReceipt $session 'source-change-result.json'
                    if ($change.status -cne 'changed' -or $change.revision -ne 1) { throw 'Missing read-only CLI change notification.' }

                    # Navigate through the actual CLI worker, not a Stage call with test-supplied capability flags.
                    Add-Type -AssemblyName System.IO.Compression.FileSystem
                    $archive = [IO.Compression.ZipFile]::Open((Join-Path $sources 'z-catalog.zip'), 'Create')
                    try { foreach ($index in 0..500) { [void]$archive.CreateEntry("row-$index.txt") } }
                    finally { $archive.Dispose() }
                    [IO.File]::WriteAllText((Join-Path $session 'navigate.tmp'), '{"revision":1,"direction":"next"}')
                    [IO.File]::Move((Join-Path $session 'navigate.tmp'), (Join-Path $session 'navigate.json'))
                    $next = Read-TestReceipt $session 'navigate-result.json'
                    if ($next.status -cne 'ok' -or $next.revision -ne 1 -or
                        $next.request -cnotmatch '^[0-9a-f]{8}-(?:[0-9a-f]{4}-){3}[0-9a-f]{12}$') { throw 'Invalid CLI navigation reply.' }
                    $sibling = Join-Path (Split-Path -Parent $session) $next.request
                    $catalog = Read-TestReceipt $sibling 'request.previewreq'
                    if ($catalog.name -cne 'z-catalog.zip' -or $catalog.overview.entries.Count -ne 500 -or
                        $catalog.overview.total -ne 501 -or !$catalog.overview.listLimited -or
                        $catalog.sessionParts.kind -cne 'archive' -or $catalog.sessionParts.session -cne $next.request -or
                        $catalog.editable -or $catalog.saveMode -or $catalog.explorerSelection) { throw 'Invalid CLI archive offer.' }
                    [IO.File]::WriteAllText($release, '')
                }
            }
            if (!$cli.WaitForExit(3500)) { throw "CLI process did not exit (wait=$waitMode)." }
            if (![Threading.Tasks.Task]::WaitAll([Threading.Tasks.Task[]]@($stdout, $stderr), 1500)) {
                throw "CLI exited with a pipe still open (stdout EOF=$($stdout.IsCompleted), stderr EOF=$($stderr.IsCompleted), wait=$waitMode)."
            }
            if ($cli.ExitCode -ne 0 -or $stdout.Result -or $stderr.Result) {
                throw "Unexpected CLI result: $($cli.ExitCode) stdout=$($stdout.Result) stderr=$($stderr.Result)"
            }
            if (!$waitMode) {
                $runnerId = [int][IO.File]::ReadAllText((Join-Path $session 'isolated'))
                if ((Get-Process -Id $runnerId -ErrorAction Stop).Path -ne $runner) { throw 'Probe is not alive at pipe EOF.' }
            }
        } finally {
            if ($WithViewer) {
                if (!$waitMode -and $session -and $viewer -and !$viewer.HasExited) { Close-TestViewer $session }
            } else { [IO.File]::WriteAllText($release, '') }
            $cli.Dispose()
        }
        $timer.Restart()
        while ((Test-Path -LiteralPath $session) -and $timer.ElapsedMilliseconds -lt 5000) { Start-Sleep -Milliseconds 40 }
        if (Test-Path -LiteralPath $session) { throw 'Worker did not clean its session after close.' }
        if (!$WithViewer) { Remove-Item -LiteralPath $started,$release }
        Write-Host "CLI process exit and stdout/stderr EOF verified (wait=$waitMode)."
    }
    $version = (Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot '../app/nsh.json') | ConvertFrom-Json).version
    foreach ($case in @(
        @{ Arg = '--help'; Code = 0; StdOut = '^Usage: flashpeek '; StdErr = '\A\z' }
        @{ Arg = '--version'; Code = 0; StdOut = ('\AFlashPeek ' + [regex]::Escape($version) + '\s*\z'); StdErr = '\A\z' }
        @{ Arg = '--invalid-pipe-test-option'; Code = 2; StdOut = '\A\z'; StdErr = '^flashpeek: Unexpected option' }
        @{ Arg = '"one.txt" "two.txt"'; Code = 2; StdOut = '\A\z'; StdErr = '^flashpeek: Specify exactly one path' }
    )) {
        $info.Arguments = $case.Arg
        $cli = [Diagnostics.Process]::Start($info)
        try {
            $stdout = $cli.StandardOutput.ReadToEndAsync()
            $stderr = $cli.StandardError.ReadToEndAsync()
            if (!$cli.WaitForExit(3500) -or ![Threading.Tasks.Task]::WaitAll([Threading.Tasks.Task[]]@($stdout,$stderr), 1500) -or
                $cli.ExitCode -ne $case.Code -or $stdout.Result -cnotmatch $case.StdOut -or $stderr.Result -cnotmatch $case.StdErr) {
                throw "Unexpected CLI exit code, stdout or stderr for $($case.Arg)."
            }
        } finally { $cli.Dispose() }
    }
    Write-Host 'FlashPeek CLI help, version and stderr diagnostics verified.'
} finally {
    # Allow normal protocol cleanup even after a timeout; never touch other installations.
    if (!$WithViewer) { [IO.File]::WriteAllText((Join-Path $fixture 'release'), '') }
    $timer = [Diagnostics.Stopwatch]::StartNew()
    do {
        $owned = @(Get-Process -Name FlashPeek,FlashPeek.Runner,FlashPeekRequestHost -ErrorAction SilentlyContinue |
            Where-Object { $_.Path -and (Split-Path -Parent $_.Path) -eq $fixture })
        if ($owned.Count) { Start-Sleep -Milliseconds 50 }
    } while ($owned.Count -and $timer.ElapsedMilliseconds -lt 5000)
    $owned | Stop-Process -Force -ErrorAction SilentlyContinue
    foreach ($item in $owned) { [void]$item.WaitForExit(2000) }
    $resolved = (Get-Item -LiteralPath $fixture).FullName
    if ($resolved -eq $fixture -and (Split-Path -Parent $resolved) -eq $tempBase.TrimEnd('\')) {
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
