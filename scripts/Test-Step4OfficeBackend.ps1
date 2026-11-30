param([string]$MediaWorker = (Join-Path $PSScriptRoot '..\dist\FlashPeek\FlashPeekMedia.exe'))
$ErrorActionPreference = 'Stop'
$repo = Split-Path $PSScriptRoot
$worker = (Get-Item -LiteralPath $MediaWorker).FullName
$base = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$dir = Join-Path $base ('preview-office-test-' + [guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $dir
try {
    $versionFile = Join-Path $dir 'PreviewBuild.cs'
    'internal static class PreviewBuild { internal const string Version = "test"; }' | Set-Content -LiteralPath $versionFile -Encoding Ascii
    $sources = @(Get-ChildItem -LiteralPath (Join-Path $repo 'windows') -Filter '*.cs' -File | ForEach-Object FullName)
    $exe = Join-Path $dir 'Step4OfficeBackendTests.exe'
    $compiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
    & $compiler /nologo /unsafe /warnaserror /optimize+ /codepage:65001 /target:exe /platform:x64 /reference:System.Web.Extensions.dll /reference:System.Drawing.dll /reference:System.IO.Compression.dll /main:Step4OfficeBackendTests "/out:$exe" $sources $versionFile (Join-Path $repo 'windows\tests\Step4OfficeBackendTests.cs')
    if ($LASTEXITCODE -ne 0) { throw 'Office test compilation failed.' }
    & $exe $worker $dir $repo
    if ($LASTEXITCODE -ne 0) { throw 'Office part tests failed.' }
}
finally {
    $actual = (Resolve-Path -LiteralPath $dir).Path
    if ([IO.Path]::GetDirectoryName($actual) -eq $base.TrimEnd('\') -and [IO.Path]::GetFileName($actual) -match '^preview-office-test-[0-9a-f]{32}$') {
        Remove-Item -LiteralPath $actual -Force -Recurse
    }
}
