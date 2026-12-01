param(
    [Parameter(Mandatory)][string]$Workspace,
    [string]$Python = 'python',
    [string]$Ffmpeg = 'ffmpeg',
    [string]$SourceDir = (Join-Path $PSScriptRoot '../..'),
    [switch]$DriverOnly
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path -LiteralPath $SourceDir).Path
$destination = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($Workspace)
if (Test-Path -LiteralPath $destination) { throw 'Choose a new benchmark workspace.' }
New-Item -ItemType Directory -Path $destination | Out-Null
$csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
$sources = @(Get-ChildItem -LiteralPath (Join-Path $repo 'windows') -Filter '*.cs' -File | ForEach-Object FullName)
# Compile only the benchmark host; the production package is not copied or changed.
$versionDeclaration = Join-Path $destination 'PreviewBuild.g.cs'
$version = (Get-Content -Raw -LiteralPath (Join-Path $repo 'app/nsh.json') | ConvertFrom-Json).version
if ($version -cnotmatch '^[0-9A-Za-z.+-]+$') { throw 'Invalid package version.' }
'internal static class PreviewBuild { internal const string Version = "' + $version + '"; }' |
    Set-Content -LiteralPath $versionDeclaration -Encoding Ascii
& $csc /nologo /unsafe /warnaserror /optimize+ /codepage:65001 /target:exe /platform:x64 /define:PREVIEW_LIFECYCLE_AUDIT /reference:System.Web.Extensions.dll /reference:System.IO.Compression.dll /main:PreviewBenchmark "/out:$destination\FlashPeekBenchmark.exe" $sources $versionDeclaration (Join-Path $PSScriptRoot 'PreviewBenchmark.cs')
if ($LASTEXITCODE) { throw 'FlashPeek benchmark host compilation failed.' }
if ($DriverOnly) { return }
& $Python (Join-Path $PSScriptRoot 'fixtures.py') (Join-Path $destination 'fixtures') --ffmpeg $Ffmpeg
if ($LASTEXITCODE) { throw 'Fixture generation failed.' }
