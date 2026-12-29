# Keep local, CI and release verification in the same order: targets share an output directory.
[CmdletBinding()]
param()

$ErrorActionPreference = 'Stop'
$build = Join-Path $PSScriptRoot 'Build-Native.ps1'
& $build -CoreTestsOnly
& $build -Phase2TestsOnly
& $build -Phase3TestsOnly
& $build -Phase4TestsOnly
