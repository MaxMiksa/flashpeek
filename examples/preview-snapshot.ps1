# Launch a synthetic, read-only text snapshot. Never pass an original document.
[CmdletBinding()]
param([Parameter(Mandatory)][string]$ExePath)
$ErrorActionPreference = 'Stop'
$exe = (Get-Item -LiteralPath $ExePath -ErrorAction Stop).FullName
$root = Join-Path ([Environment]::GetFolderPath('ApplicationData')) 'dev.flashpeek.windows\requests'
$session = Join-Path $root ([Guid]::NewGuid().ToString('D'))
[void][IO.Directory]::CreateDirectory($session)
$request = Join-Path $session 'request.previewreq'
$terminal = @('closed', 'failed', 'blocked', 'open', 'locate')
$cleanup = $true
try {
    $json = @{name='hello.txt'; size=5; body='Hello'; truncated=$false} | ConvertTo-Json -Compress
    [IO.File]::WriteAllText($request, $json, [Text.UTF8Encoding]::new($false))
    $viewer = Start-Process -FilePath $exe -ArgumentList ('--new-window "' + $request + '"') -PassThru
    $cleanup = $false
    $deadline = [DateTime]::UtcNow.AddMinutes(5)
    $ready = $false
    while ([DateTime]::UtcNow -lt $deadline) {
        foreach ($marker in $terminal) {
            if ([IO.File]::Exists((Join-Path $session $marker))) {
                # The standalone writer can still hold the marker open briefly.
                if (!$viewer.WaitForExit(5000)) {
                    throw "Viewer is still exiting. Inspect the session later: $session"
                }
                $cleanup = $true
                if ($marker -in 'failed','blocked') { throw "Snapshot: $marker" }
                Write-Output "Snapshot: $marker"
                return
            }
        }
        if (!$ready -and [IO.File]::Exists((Join-Path $session 'ready'))) {
            $ready = $true
            Write-Output 'Ready. Close the preview to finish.'
        }
        if ($viewer.HasExited) {
            $cleanup = $true
            if ([IO.File]::Exists((Join-Path $session 'closed'))) { return }
            throw "Standalone viewer exited without a close marker (code $($viewer.ExitCode))."
        }
        Start-Sleep -Milliseconds 150
    }
    throw "Timeout. After the preview closes, inspect the example session: $session"
} finally {
    if ($cleanup) {
        # Never recursively remove a requests tree or another session's files.
        foreach ($name in @('request.previewreq','presented','ready') + $terminal) {
            [IO.File]::Delete((Join-Path $session $name))
        }
        [IO.Directory]::Delete($session, $false)
    }
}
