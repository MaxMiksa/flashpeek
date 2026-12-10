function Get-PreviewYogaLibrary {
    param(
        [string]$Compiler, [string[]]$Includes, [string]$Toolchain, [string]$YogaRoot, [switch]$Ltcg
    )
    $inputs = @(Get-ChildItem -LiteralPath (Join-Path $YogaRoot 'yoga') -File -Recurse |
        Where-Object Extension -In '.cpp', '.h' | Sort-Object FullName)
    $sources = @($inputs | Where-Object Extension -eq '.cpp')
    if (!$sources.Count) { throw 'Vendored Yoga sources are missing.' }
    $dir = [IO.Directory]::CreateDirectory((Join-Path $PSScriptRoot "..\dist\.cache\yoga\$Toolchain")).FullName
    $name = if ($Ltcg) { 'yoga-x64-ltcg.lib' } else { 'yoga-x64.lib' }
    $library = Join-Path $dir $name
    $cached = Get-Item -LiteralPath $library -ErrorAction SilentlyContinue
    if ($cached -and !($inputs | Where-Object LastWriteTimeUtc -gt $cached.LastWriteTimeUtc |
            Select-Object -First 1)) { return $library }

    $objects = @($sources | ForEach-Object { $_.BaseName + '.obj' })
    if (@($objects | Sort-Object -Unique).Count -ne $objects.Count) { throw 'Duplicate Yoga source basenames.' }
    $work = [IO.Directory]::CreateDirectory((Join-Path $dir ([Guid]::NewGuid().ToString('N')))).FullName
    $built = Join-Path $work $name
    Push-Location -LiteralPath $work
    try {
        $flags = @('/nologo','/std:c++20','/utf-8','/O2','/MT','/EHsc','/W0','/c',"/I$YogaRoot")
        if ($Ltcg) { $flags += '/GL' }
        & $Compiler @flags @Includes $sources.FullName | Out-Host
        if ($LASTEXITCODE -ne 0) { throw 'Vendored Yoga compilation failed.' }
        & (Join-Path (Split-Path $Compiler) 'lib.exe') /nologo "/OUT:$built" @objects | Out-Host
        if ($LASTEXITCODE -ne 0) { throw 'Vendored Yoga library creation failed.' }
        if ([IO.File]::Exists($library)) {
            [IO.File]::Replace($built, $library, [Management.Automation.Language.NullString]::Value)
        } else {
            [IO.File]::Move($built, $library)
        }
    } finally {
        foreach ($file in ($objects + @($name))) {
            if (Test-Path -LiteralPath $file -PathType Leaf) { Remove-Item -LiteralPath $file }
        }
        Pop-Location
        Remove-Item -LiteralPath $work
    }
    return $library
}

function Build-PreviewNative {
    param(
        [Parameter(Mandatory)][string]$OutputFile,
        [Parameter(Mandatory)][string[]]$Sources,
        [Parameter(Mandatory)][string]$Subsystem,
        [Parameter(Mandatory)][string[]]$Libraries,
        [string]$Manifest,
        [ValidateSet("c++17","c++20")][string]$CppStandard = "c++17",
        [switch]$AppIcon,
        [switch]$DesignTokens,
        [switch]$Yoga,
        [switch]$Ltcg
    )
    if ($DesignTokens) { & (Join-Path $PSScriptRoot 'Generate-DesignTokens.ps1') }
    $vsWhere = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio\Installer\vswhere.exe'
    if (!(Test-Path -LiteralPath $vsWhere -PathType Leaf)) { throw 'Install the Visual Studio C++ Build Tools and Windows SDK.' }
    $vs = & $vsWhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
    if (!$vs) { throw 'Visual Studio C++ x64 Build Tools are required.' }
    $vcVersion = (Get-Content -Raw -LiteralPath (Join-Path $vs 'VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt')).Trim()
    $vc = Join-Path $vs "VC\Tools\MSVC\$vcVersion"
    $cl = Join-Path $vc 'bin\Hostx64\x64\cl.exe'
    $sdk = (Get-ItemProperty -LiteralPath 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots').KitsRoot10
    $sdkVersion = Get-ChildItem -LiteralPath (Join-Path $sdk 'Include') -Directory |
        Where-Object { $_.Name -match '^\d+\.\d+\.\d+\.\d+$' -and
            (Test-Path -LiteralPath (Join-Path $_.FullName 'cppwinrt\winrt\Windows.Data.Pdf.h')) -and
            (Test-Path -LiteralPath (Join-Path $sdk "Lib\$($_.Name)\um\x64\mfreadwrite.lib")) -and
            (!$AppIcon -or (Test-Path -LiteralPath (Join-Path $sdk "bin\$($_.Name)\x64\rc.exe"))) } |
        Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1 -ExpandProperty Name
    if (!$sdkVersion) { throw 'A Windows SDK with C++/WinRT PDF headers and x64 Media Foundation libraries is required.' }
    $includes = @("/I$vc\include") + @('ucrt','shared','um','winrt','cppwinrt' | ForEach-Object { "/I$sdk\Include\$sdkVersion\$_" })
    $libPaths = @("/LIBPATH:$vc\lib\x64","/LIBPATH:$sdk\Lib\$sdkVersion\ucrt\x64","/LIBPATH:$sdk\Lib\$sdkVersion\um\x64")
    if ($Yoga) {
        $yogaRoot = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '..\native\third_party\yoga')).ProviderPath
        $libraries += Get-PreviewYogaLibrary -Compiler $cl -Includes $includes -Toolchain "$vcVersion-$sdkVersion" -YogaRoot $yogaRoot -Ltcg:$Ltcg
        $includes += @("/external:I$yogaRoot", '/external:W0')
    }
    $output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputFile)
    $sourcePaths = @($Sources | ForEach-Object { Join-Path $PSScriptRoot "..\windows\$_" })
    $objects = @($sourcePaths | ForEach-Object { [IO.Path]::GetFileNameWithoutExtension($_) + '.obj' })
    $linkArgs = @('/link',"/SUBSYSTEM:$Subsystem") + $libPaths + $Libraries
    if ($Ltcg) { $linkArgs += '/LTCG' }
    if ($Manifest) { $linkArgs += @('/MANIFEST:EMBED', ('/MANIFESTINPUT:' + (Join-Path $PSScriptRoot "..\windows\$Manifest"))) }
    $objectDir = Join-Path (Split-Path $output) ('.preview-build-' + [Guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $objectDir | Out-Null
    $nativeOldPath = $env:Path
    Push-Location -LiteralPath $objectDir
    try {
        if ($Manifest) { $env:Path = "$sdk\bin\$sdkVersion\x64;$nativeOldPath" }
        if ($AppIcon) {
            $iconDir = Join-Path $PSScriptRoot '..\assets\icons'
            $iconRc = Join-Path $PSScriptRoot '..\windows\PreviewIcon.rc'
            & (Join-Path $sdk "bin\$sdkVersion\x64\rc.exe") /nologo /i $iconDir /i (Split-Path $iconRc) /fo PreviewIcon.res $iconRc
            if ($LASTEXITCODE -ne 0) { throw "$OutputFile icon resource compilation failed." }
            $sourcePaths += 'PreviewIcon.res'
        }
        $compileFlags = @('/nologo',"/std:$CppStandard",'/utf-8','/O2','/MT','/EHsc','/W4','/WX')
        if ($Ltcg) { $compileFlags += '/GL' }
        $nativeArgs = $compileFlags + $includes +
            @("/Fe$output") + $sourcePaths + $linkArgs
        & $cl @nativeArgs
        if ($LASTEXITCODE -ne 0) { throw "$OutputFile compilation failed." }
    } finally {
        $env:Path = $nativeOldPath
        foreach ($object in ($objects + 'PreviewIcon.res')) {
            if (Test-Path -LiteralPath $object -PathType Leaf) { Remove-Item -LiteralPath $object }
        }
        Pop-Location
        Remove-Item -LiteralPath $objectDir
    }
}
