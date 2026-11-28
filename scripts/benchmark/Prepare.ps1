param(
    [Parameter(Mandatory)][string]$BetterCodexRepo,
    [Parameter(Mandatory)][string]$QuickLookArchive,
    [Parameter(Mandatory)][string]$NshExe,
    [Parameter(Mandatory)][string]$Workspace,
    [string]$PreviewRef = 'HEAD',
    [string]$BetterCodexRef = 'beba83f',
    [string]$Python = 'python',
    [string]$Ffmpeg = 'ffmpeg'
)
$ErrorActionPreference = 'Stop'
$previewRepo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
$bridgeRepo = (Resolve-Path -LiteralPath $BetterCodexRepo).Path
$nsh = (Resolve-Path -LiteralPath $NshExe).Path
$archive = (Resolve-Path -LiteralPath $QuickLookArchive).Path
# Official GitHub release digest for the portable QuickLook 4.5.0 .7z.
if ((Get-FileHash -Algorithm SHA256 -LiteralPath $archive).Hash -ine 'd1d578deb75b83ea09255b89382b088d35d38125c0c2b309825b1e20ac962b91') {
    throw 'Expected the unmodified QuickLook-4.5.0.7z official release.'
}
$destination = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Workspace)
if (Test-Path -LiteralPath $destination) { throw 'Choose a new benchmarking workspace.' }
function Resolve-Commit($repo, $ref) {
    $commit = git -C $repo rev-parse --verify --end-of-options "$ref^{commit}"
    if ($LASTEXITCODE -or $commit -notmatch '^[a-f0-9]{40}$') { throw 'Failed to resolve the benchmark revision.' }
    $commit
}
function Export-Commit($repo, $commit, $name, $paths) {
    $zip = Join-Path $destination "$name.zip"
    $out = Join-Path $destination $name
    git -C $repo archive --format=zip "--output=$zip" $commit @paths
    if ($LASTEXITCODE) { throw 'Git archive failed.' }
    Expand-Archive -LiteralPath $zip -DestinationPath $out
    $out
}
function Set-IsolatedAppId($path) {
    $id = 'dev.bettercodex.workspace-preview'
    $old = [IO.File]::ReadAllText($path)
    if (!$old.Contains($id)) { throw "Expected the original app identifier in $path." }
    [IO.File]::WriteAllText($path, $old.Replace($id, 'dev.bettercodex.preview-benchmark'))
}
$previewCommit = Resolve-Commit $previewRepo $PreviewRef
$bridgeCommit = Resolve-Commit $bridgeRepo $BetterCodexRef
New-Item -ItemType Directory -Path $destination | Out-Null
$previewSource = Export-Commit $previewRepo $previewCommit 'source' @()
$bridgeSource = Export-Commit $bridgeRepo $bridgeCommit 'bridge' @('src/interface/workspace_tree')
foreach ($name in 'app/nsh.json','windows/launch/PreviewLauncher.cpp','windows/PreviewRequest.cs') {
    Set-IsolatedAppId (Join-Path $previewSource $name)
}
Set-IsolatedAppId (Join-Path $bridgeSource 'src/interface/workspace_tree/preview-bridge.cjs')
& (Join-Path $previewSource 'scripts/Build-Preview.ps1') -NshExe $nsh -OutputDir (Join-Path $destination 'package')

$quickLook = Join-Path $destination 'quicklook'
New-Item -ItemType Directory -Path $quickLook | Out-Null
tar -xf $archive -C $quickLook
if ($LASTEXITCODE -or !(Test-Path -LiteralPath (Join-Path $quickLook 'portable.lock') -PathType Leaf)) {
    throw 'Portable QuickLook extraction failed.'
}
$isolatedConfig = Join-Path $quickLook 'UserData'
New-Item -ItemType Directory -Path $isolatedConfig | Out-Null
[IO.File]::WriteAllText((Join-Path $isolatedConfig 'QuickLook.config'),
    '<Settings><DisableAutoUpdateCheck>True</DisableAutoUpdateCheck><ShowInTaskbar>True</ShowInTaskbar></Settings>')

& $Python (Join-Path $PSScriptRoot 'fixtures.py') (Join-Path $destination 'fixtures') --ffmpeg $Ffmpeg
if ($LASTEXITCODE) { throw 'Fixture generation failed.' }
[pscustomobject]@{preview = $previewCommit; betterCodex = $bridgeCommit; quickLook = '4.5.0'} |
    ConvertTo-Json -Compress | Set-Content -LiteralPath (Join-Path $destination 'revisions.json') -Encoding UTF8
