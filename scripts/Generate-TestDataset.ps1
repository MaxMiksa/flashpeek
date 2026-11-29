[CmdletBinding()]
param(
    [string]$OutputDir,
    [switch]$Clean
)

$ErrorActionPreference = 'Stop'
if (-not $PSBoundParameters.ContainsKey('OutputDir')) {
    $OutputDir = Join-Path (Split-Path -Parent $PSScriptRoot) 'test-data'
}
$generator = Join-Path $PSScriptRoot 'generate-test-dataset.py'
$pythonArgs = @('-X', 'utf8', $generator, '--output', $OutputDir, '--ffmpeg')
if ($Clean) {
    $pythonArgs += '--clean'
}

$launcher = Get-Command py -CommandType Application -ErrorAction SilentlyContinue
if ($launcher) {
    & $launcher.Source -3.11 @pythonArgs
} else {
    $python = Get-Command python -CommandType Application -ErrorAction Stop
    & $python.Source @pythonArgs
}
exit $LASTEXITCODE
