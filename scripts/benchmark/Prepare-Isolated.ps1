param([Parameter(Mandatory)][string]$PackageDir,[Parameter(Mandatory)][string]$Workspace,[switch]$EnableBenchmarkSpace,[string]$SourceDir,[switch]$IsolateStorage)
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
$repo = if ($SourceDir) { (Resolve-Path -LiteralPath $SourceDir).Path } else { (Resolve-Path (Join-Path $PSScriptRoot '../..')).Path }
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
if ($IsolateStorage) {
    # Redirect only this freshly copied launcher, including its request observer.
    # No Registry / profile override and no production fallback if the variable is absent.
    $signature = 'std::wstring knownFolder(REFKNOWNFOLDERID id) {'
    $start = $new.IndexOf($signature)
    $end = if ($start -ge 0) { $new.IndexOf("`n}", $start) } else { -1 }
    if ($end -lt 0) { throw 'Missing launcher known-folder helper.' }
    $new = $new.Substring(0, $start) + @'
std::wstring knownFolder(REFKNOWNFOLDERID id) {
    wchar_t path[32768]{};
    const auto name = IsEqualGUID(id, FOLDERID_RoamingAppData) ? L"FLASHPEEK_BENCH_ROAMING" : L"FLASHPEEK_BENCH_LOCAL";
    const auto size = GetEnvironmentVariableW(name, path, ARRAYSIZE(path));
    return size && size < ARRAYSIZE(path) ? std::wstring(path, size) : std::wstring();
}
'@ + $new.Substring($end + 2)
}
[IO.File]::WriteAllText($cpp,$new)
$cpp = Join-Path $destination 'windows/hotkey/PreviewHotkey.cpp'
$testDefines = "#define PREVIEW_TEST_LISTENER 1`r`n"
if ($EnableBenchmarkSpace) {
    if ($env:GITHUB_ACTIONS -cne 'true' -or $env:RUNNER_ENVIRONMENT -cne 'github-hosted') {
        throw 'Benchmark Space is only built on a disposable GitHub-hosted runner.'
    }
    $hotkey = [IO.File]::ReadAllText($cpp)
    $callback = 'LRESULT CALLBACK keyboard('
    $injectedGate = '!(input.flags & LLKHF_INJECTED)'
    $legacyGate = "$injectedGate && (key == VK_SPACE || key == VK_ESCAPE)"
    $releaseGate = if ($hotkey.Contains($legacyGate)) { $legacyGate } else { $injectedGate }
    if ([regex]::Matches($hotkey, [regex]::Escape($callback)).Count -ne 1 -or
        [regex]::Matches($hotkey, [regex]::Escape($releaseGate)).Count -ne 1) {
        throw 'This version is not compatible with the isolated desktop benchmark hook.'
    }
    $helper = @'
ULONG_PTR benchmarkSetting(const wchar_t* name) {
    wchar_t value[17]{};
    const DWORD size = GetEnvironmentVariableW(name, value, ARRAYSIZE(value));
    if (!size || size >= ARRAYSIZE(value)) return 0;
    for (DWORD i = 0; i < size; ++i) {
        const wchar_t ch = value[i];
        if (!((ch >= L'0' && ch <= L'9') || (ch >= L'a' && ch <= L'f'))) return 0;
    }
    return static_cast<ULONG_PTR>(std::wcstoull(value, nullptr, 16));
}

bool benchmarkSpace(const KBDLLHOOKSTRUCT& input) {
    // This is test routing, not authentication. The runner owns the window,
    // synthetic fixtures and separate listener; none of this exists in release builds.
    static const auto marker = benchmarkSetting(L"FLASHPEEK_BENCH_KEY_TAG");
    static const auto root = reinterpret_cast<HWND>(benchmarkSetting(L"FLASHPEEK_BENCH_EXPLORER_HWND"));
    return marker && root && input.vkCode == VK_SPACE && input.dwExtraInfo == marker &&
        !(input.flags & LLKHF_LOWER_IL_INJECTED) && GetForegroundWindow() == root &&
        (named(root, L"CabinetWClass") || named(root, L"ExploreWClass"));
}

'@
    $testGate = $releaseGate.Replace($injectedGate, "($injectedGate || benchmarkSpace(input))")
    $hotkey = "#include <cstdlib>`r`n" + $hotkey.Replace($releaseGate, $testGate).Replace($callback, "$helper`r`n$callback")
} else {
    $hotkey = [IO.File]::ReadAllText($cpp)
}
[IO.File]::WriteAllText($cpp, $testDefines + $hotkey)
. (Join-Path $destination 'scripts/PreviewNativeBuild.ps1')
Build-PreviewNative -OutputFile "$package/FlashPeek.exe" -AppIcon -Sources 'launch/PreviewLauncher.cpp' -Subsystem WINDOWS -Libraries @('user32.lib','shell32.lib','advapi32.lib','ole32.lib','uuid.lib') -Manifest 'launch/PreviewLauncher.manifest'
if (!$IsolateStorage) {
    Build-PreviewNative -OutputFile "$package/FlashPeekHotkey.exe" -AppIcon -Sources 'hotkey/PreviewHotkey.cpp' -Subsystem WINDOWS -Libraries @('user32.lib','advapi32.lib','shell32.lib','gdi32.lib') -Manifest 'hotkey/PreviewHotkey.manifest'
} else {
    # This suite exercises the broker and renderer, not any global listener.
    Remove-Item -LiteralPath (Join-Path $package 'FlashPeekHotkey.exe')
}
