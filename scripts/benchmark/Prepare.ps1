param(
    [Parameter(Mandatory)][string]$QuickLookArchive,
    [Parameter(Mandatory)][string]$NshExe,
    [Parameter(Mandatory)][string]$Workspace,
    [string]$PreviewRef = 'HEAD',
    [string]$Python = 'python',
    [string]$Ffmpeg = 'ffmpeg'
)
$ErrorActionPreference = 'Stop'
$previewRepo = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../..')).Path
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
function Export-Commit($repo, $commit, $name) {
    $zip = Join-Path $destination "$name.zip"
    $out = Join-Path $destination $name
    git -C $repo archive --format=zip "--output=$zip" $commit
    if ($LASTEXITCODE) { throw 'Git archive failed.' }
    Expand-Archive -LiteralPath $zip -DestinationPath $out
    $out
}
function Set-IsolatedAppId($path) {
    $id = 'dev.preview.windows'
    $old = [IO.File]::ReadAllText($path)
    if (!$old.Contains($id)) { throw "Expected the original app identifier in $path." }
    [IO.File]::WriteAllText($path, $old.Replace($id, 'dev.preview.benchmark'))
}
$previewCommit = Resolve-Commit $previewRepo $PreviewRef
New-Item -ItemType Directory -Path $destination | Out-Null
$previewSource = Export-Commit $previewRepo $previewCommit 'source'
foreach ($name in 'app/nsh.json','windows/launch/PreviewLauncher.cpp','windows/PreviewRequest.cs') {
    Set-IsolatedAppId (Join-Path $previewSource $name)
}
$cliSource = Join-Path $previewSource 'windows/PreviewCli.cs'
if ((Test-Path -LiteralPath $cliSource) -and (Select-String -LiteralPath $cliSource -SimpleMatch 'nsh.app.dev.preview.windows' -Quiet)) {
    Set-IsolatedAppId $cliSource
}
& (Join-Path $previewSource 'scripts/Build-Preview.ps1') -NshExe $nsh -OutputDir (Join-Path $destination 'package')

$csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
$sources = @(Get-ChildItem -LiteralPath (Join-Path $previewSource 'windows') -Filter '*.cs' -File | ForEach-Object FullName)
$driver = Join-Path $previewSource 'scripts/benchmark/PreviewBenchmark.cs'
$driverExe = Join-Path $destination 'PreviewBenchmark.exe'
& $csc /nologo /unsafe /warnaserror /optimize+ /codepage:65001 /target:exe /platform:x64 /reference:System.Web.Extensions.dll /main:PreviewBenchmark "/out:$driverExe" $sources $driver
if ($LASTEXITCODE) { throw 'Preview benchmark host compilation failed.' }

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
[pscustomobject]@{preview = $previewCommit; quickLook = '4.5.0'} |
    ConvertTo-Json -Compress | Set-Content -LiteralPath (Join-Path $destination 'revisions.json') -Encoding UTF8
