$ErrorActionPreference = 'Stop'
$base = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$work = Join-Path $base ('flashpeek-child-test-' + [Guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path $work
try {
    $version = Join-Path $work 'PreviewBuild.g.cs'
    'internal static class PreviewBuild { internal const string Version = "test"; }' | Set-Content $version
    $sources = @(Get-ChildItem -LiteralPath (Join-Path $PSScriptRoot '..') -Filter '*.cs' -File | ForEach-Object FullName)
    $exe = Join-Path $work 'ChildTests.exe'
    & "$env:WINDIR\Microsoft.NET\Framework64\v4.0.30319\csc.exe" /nologo /unsafe /warnaserror /codepage:65001 /platform:x64 /r:System.Web.Extensions.dll /r:System.IO.Compression.dll /main:ChildWindowTests "/out:$exe" $sources $version (Join-Path $PSScriptRoot 'ChildWindowTests.cs')
    if ($LASTEXITCODE) { throw 'Compilation failed' }
    foreach ($probe in 'FlashPeek.exe','FlashPeek.Runner.exe') { Copy-Item -LiteralPath $exe -Destination (Join-Path $work $probe) }
    & $exe
    if ($LASTEXITCODE) { throw 'Child window tests failed' }
} finally {
    $resolved = (Get-Item -LiteralPath $work).FullName
    if ($resolved -eq $work -and (Split-Path -Parent $resolved) -eq $base.TrimEnd('\')) {
        Remove-Item -LiteralPath $resolved -Recurse -Force
    }
}
