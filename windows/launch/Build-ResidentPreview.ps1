# Build a portable FlashPeek package with its source-built NSH release host.
# Keep the SDK, Cargo artifacts and the actual package separate from any installation.
param(
    [Parameter(Mandatory)][string]$OutputDir,
    [Parameter(Mandatory)][string]$BuildDir,
    [string]$NshExe = (Get-Command nsh.exe -CommandType Application).Source,
    [switch]$Offline
)
$ErrorActionPreference = 'Stop'
$repo = (Resolve-Path "$PSScriptRoot/../..").Path
$work = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($BuildDir)
$out = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDir)
if (Test-Path -LiteralPath $out) { throw 'Choose a new package output directory.' }
if ([IO.Path]::GetFileName($NshExe) -ine 'nsh.exe' -or (& $NshExe --version) -notmatch '\b0\.7\.2\b') {
    throw 'Expected the official NSH 0.7.2 CLI.'
}
$installedSdk = Split-Path (Split-Path (Get-Item -LiteralPath $NshExe).FullName)
$cargoTarget = Join-Path $work 'target'
if (!((rustc -vV) -contains 'host: x86_64-pc-windows-msvc') -or $env:CARGO_BUILD_TARGET) {
    throw 'Use native x64 MSVC Rust without a cross-compilation target.'
}
$cargoArgs = @('build','--release','--locked',
    '--manifest-path',"$PSScriptRoot/resident-runner/Cargo.toml",'--target-dir',$cargoTarget)
if ($Offline) { $cargoArgs += '--offline' }
& cargo @cargoArgs
if ($LASTEXITCODE) { throw 'Could not build the release renderer.' }

# NSH 0.7.2 looks next to its own CLI for the prebuilt host. Use a fresh
# private layout: NSH's normal packager still stamps the product resources.
$sdk = Join-Path $work ('sdk-' + [guid]::NewGuid().ToString('N'))
$null = New-Item -ItemType Directory -Path "$sdk/bin","$sdk/runtime/windows" -Force
try {
    Copy-Item -LiteralPath $NshExe -Destination "$sdk/bin/nsh.exe"
    Copy-Item -LiteralPath "$installedSdk/LICENSE-APACHE" -Destination $sdk
    Copy-Item -LiteralPath "$cargoTarget/release/flashpeek-resident-runner.exe" -Destination "$sdk/runtime/windows/nsh-windows-app.exe"
    & "$repo/scripts/Build-Preview.ps1" -NshExe "$sdk/bin/nsh.exe" -OutputDir $out
} finally {
    # Only unlink files this invocation created in the fresh SDK layout.
    foreach ($entry in 'runtime/windows/nsh-windows-app.exe','bin/nsh.exe','LICENSE-APACHE',
            'runtime/windows','runtime','bin') {
        $path = Join-Path $sdk $entry
        if (Test-Path -LiteralPath $path) { Remove-Item -LiteralPath $path -ErrorAction Stop }
    }
    Remove-Item -LiteralPath $sdk
}
