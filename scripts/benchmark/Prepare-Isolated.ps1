param([Parameter(Mandatory)][string]$PackageDir,[Parameter(Mandatory)][string]$Workspace,[switch]$EnableBenchmarkSpace)
$ErrorActionPreference = 'Stop'
$destination = Join-Path (Resolve-Path -LiteralPath $Workspace).Path 'isolated'
if (Test-Path -LiteralPath $destination) { throw 'Choose a fresh workspace.' }
$package = Join-Path $destination 'FlashPeek'
New-Item -ItemType Directory -Path $destination | Out-Null
Copy-Item -LiteralPath $PackageDir -Recurse -Destination $package
$id = 'dev.flashpeek.windows.bench-' + [guid]::NewGuid().ToString('N')
foreach ($dir in 'nsh','nsh-independent') {
    $file = Join-Path $package "$dir/app.json"
    $manifest = Get-Content -Raw -LiteralPath $file | ConvertFrom-Json
    if ($manifest.id -cne 'dev.flashpeek.windows.v2') { throw 'Expected the production app ID.' }
    $manifest.id = $id
    [IO.File]::WriteAllText($file, ($manifest | ConvertTo-Json -Depth 32 -Compress))
}
# Compile from a local source mirror. Keep the benchmark listener and receiver
# separate from production. Opt in to tagged test Space only for desktop QA.
$repo = (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path
foreach ($dir in 'windows','scripts') { New-Item -ItemType Directory -Path (Join-Path $destination $dir) | Out-Null }
foreach ($entry in 'launch','hotkey','ProcessArguments.h','PreviewIcon.h','PreviewIcon.rc','ShellIconTheme.h') {
    Copy-Item -LiteralPath (Join-Path $repo "windows/$entry") -Recurse -Destination (Join-Path $destination 'windows')
}
Copy-Item -LiteralPath (Join-Path $repo 'assets') -Recurse -Destination $destination
Copy-Item -LiteralPath (Join-Path $repo 'scripts/PreviewNativeBuild.ps1') -Destination (Join-Path $destination 'scripts')
$cpp = Join-Path $destination 'windows/launch/PreviewLauncher.cpp'
$old = [IO.File]::ReadAllText($cpp)
$new = $old.Replace('L"nsh.app.dev.flashpeek.windows.v2"', ('L"nsh.app.' + $id + '"'))
if ($old -ceq $new) { throw 'Missing launcher channel.' }
[IO.File]::WriteAllText($cpp,$new)
$cpp = Join-Path $destination 'windows/hotkey/PreviewHotkey.cpp'
$testDefines = "#define PREVIEW_TEST_LISTENER 1`r`n"
if ($EnableBenchmarkSpace) {
    if ($env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted') {
        throw 'Benchmark Space is only built on a disposable GitHub-hosted runner.'
    }
    $testDefines += "#define PREVIEW_TEST_INJECT_SPACE 1`r`n"
}
[IO.File]::WriteAllText($cpp, $testDefines + [IO.File]::ReadAllText($cpp))
. (Join-Path $destination 'scripts/PreviewNativeBuild.ps1')
Build-PreviewNative -OutputFile "$package/FlashPeek.exe" -AppIcon -Sources 'launch/PreviewLauncher.cpp' -Subsystem WINDOWS -Libraries @('user32.lib','shell32.lib','advapi32.lib','ole32.lib','uuid.lib') -Manifest 'launch/PreviewLauncher.manifest'
Build-PreviewNative -OutputFile "$package/FlashPeekHotkey.exe" -AppIcon -Sources 'hotkey/PreviewHotkey.cpp' -Subsystem WINDOWS -Libraries @('user32.lib','advapi32.lib','shell32.lib','gdi32.lib') -Manifest 'hotkey/PreviewHotkey.manifest'
