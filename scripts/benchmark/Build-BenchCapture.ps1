[CmdletBinding()]
param(
    [string]$OutputDir
)

$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot '..\PreviewNativeBuild.ps1')

if (!$OutputDir) {
    $OutputDir = Join-Path $PSScriptRoot '..\..\dist\native-bench'
}
New-Item -ItemType Directory -Path $OutputDir -Force | Out-Null
$outFile = Join-Path $OutputDir 'BenchCapture.exe'

Build-PreviewNative `
    -OutputFile $outFile `
    -Sources @('..\scripts\benchmark\bench_capture.cpp') `
    -Subsystem 'CONSOLE' `
    -Libraries @('user32.lib', 'gdi32.lib', 'd3d11.lib', 'dxgi.lib') `
    -CppStandard 'c++20'
