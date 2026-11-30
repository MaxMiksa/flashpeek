param(
    [Parameter(Mandatory)][string]$SourceDir,
    [Parameter(Mandatory)][string]$OutputDir
)
$ErrorActionPreference = 'Stop'
$source = (Resolve-Path -LiteralPath $SourceDir).Path
$out = (New-Item -ItemType Directory -Path $OutputDir).FullName
$windows = Join-Path $source 'windows'
$media = Join-Path $out 'FlashPeekMedia.exe'
# v0.2.0's native helper predates the C++20 switch needed by current C++/WinRT.
# Normalize this build flag only for this disposable checkout; no C++ source changes.
$native = Join-Path $source 'scripts/PreviewNativeBuild.ps1'
$old = [IO.File]::ReadAllText($native)
$legacy = $old.Contains("'/std:c++17'")
try {
    if ($legacy) { [IO.File]::WriteAllText($native, $old.Replace("'/std:c++17'", "'/std:c++20'")) }
    & (Join-Path $source 'scripts/Build-PreviewMedia.ps1') -OutputFile $media
} finally {
    if ($legacy) { [IO.File]::WriteAllText($native, $old) }
}
if (!(Test-Path -LiteralPath $media -PathType Leaf)) { throw 'Native media build did not produce its executable.' }

$version = (Get-Content -Raw -LiteralPath (Join-Path $source 'app/nsh.json') | ConvertFrom-Json).version
if ($version -cnotmatch '^[0-9A-Za-z.+-]+$') { throw 'Invalid application version.' }
$versionSource = Join-Path $out 'PreviewBuild.g.cs'
'internal static class PreviewBuild { internal const string Version = "' + $version + '"; }' |
    Set-Content -LiteralPath $versionSource -Encoding Ascii
$csc = Join-Path $env:WINDIR 'Microsoft.NET/Framework64/v4.0.30319/csc.exe'
$sources = @(Get-ChildItem -LiteralPath $windows -Filter '*.cs' -File | ForEach-Object FullName)
$sources += $versionSource
$sources += @('RequestTests.cs','CatalogTests.cs','ProductRegressions.cs','BackendFeatureTests.cs' |
    ForEach-Object { Join-Path $windows "tests/$_" })
& $csc /nologo /unsafe /warnaserror /optimize+ /codepage:65001 /target:exe /platform:x64 /reference:System.Web.Extensions.dll /reference:System.Drawing.dll /reference:System.IO.Compression.dll /main:RequestTests "/out:$out/RequestTests.exe" $sources
if ($LASTEXITCODE -ne 0) { throw 'Request benchmark host build failed.' }
