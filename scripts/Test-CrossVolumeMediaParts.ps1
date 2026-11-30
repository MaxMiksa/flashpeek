param(
    [string]$MediaWorker,
    [string]$ScratchParent = [IO.Path]::GetTempPath()
)
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot
$base = (Get-Item -LiteralPath $ScratchParent).FullName.TrimEnd('\')
$fixtures = Join-Path $repo 'test-data'
if ([IO.Path]::GetPathRoot($fixtures) -eq [IO.Path]::GetPathRoot($base + '\')) {
    throw 'Use -ScratchParent on a different local volume from test-data.'
}
$work = Join-Path ($base + '\') ('preview-cross-media-test-' + [guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $work
try {
    if (!$MediaWorker) {
        $MediaWorker = Join-Path $work 'FlashPeekMedia.exe'
        & (Join-Path $PSScriptRoot 'Build-PreviewMedia.ps1') -OutputFile $MediaWorker
    }
    $worker = (Get-Item -LiteralPath $MediaWorker).FullName
    $generated = Join-Path $work 'PreviewBuild.cs'
    'internal static class PreviewBuild { internal const string Version = "test"; }' | Set-Content -LiteralPath $generated -Encoding Ascii
    $sources = @(Get-ChildItem -LiteralPath (Join-Path $repo 'windows') -Filter '*.cs' -File | ForEach-Object FullName)
    $exe = Join-Path $work 'CrossVolumeMediaPartTests.exe'
    $csc = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
    & $csc /nologo /unsafe /warnaserror /optimize+ /codepage:65001 /target:exe /platform:x64 /reference:System.Web.Extensions.dll /reference:System.IO.Compression.dll /main:CrossVolumeMediaPartTests "/out:$exe" $sources $generated (Join-Path $repo 'windows\tests\CrossVolumeMediaPartTests.cs')
    if ($LASTEXITCODE -ne 0) { throw 'Media suite compilation failed.' }
    & $exe $worker $work (Join-Path $fixtures '13-video-01-small-640x360-4s.mp4') (Join-Path $fixtures '12-audio-02-medium-24s.wav') (Join-Path $fixtures '13-video-03-large-3840x2160-15s.mp4')
    if ($LASTEXITCODE -ne 0) { throw 'Cross-volume media tests failed.' }
} finally {
    $actual = (Resolve-Path -LiteralPath $work).Path
    if ([IO.Path]::GetDirectoryName($actual).TrimEnd('\') -eq $base -and [IO.Path]::GetFileName($actual) -match '^preview-cross-media-test-[0-9a-f]{32}$') {
        Remove-Item -LiteralPath $actual -Force -Recurse
    }
}
