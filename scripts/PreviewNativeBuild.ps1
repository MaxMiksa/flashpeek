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
        [switch]$SizeOptimized,
        [string[]]$SpeedSources = @(),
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
    $output = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputFile)
    $sourcePaths = @($Sources | ForEach-Object { Join-Path $PSScriptRoot "..\windows\$_" })
    $objects = @($sourcePaths | ForEach-Object { [IO.Path]::GetFileNameWithoutExtension($_) + '.obj' })
    $linkArgs = @('/link',"/SUBSYSTEM:$Subsystem") + $libPaths + $Libraries
    if ($Ltcg) { $linkArgs += '/LTCG' }
    if ($SizeOptimized) { $linkArgs += @('/OPT:REF', '/OPT:ICF') }
    if ($Manifest) { $linkArgs += @('/MANIFEST:EMBED', ('/MANIFESTINPUT:' + (Join-Path $PSScriptRoot "..\windows\$Manifest"))) }
    $objectDir = Join-Path (Split-Path $output) ('.preview-build-' + [Guid]::NewGuid().ToString('N'))
    New-Item -ItemType Directory -Path $objectDir | Out-Null
    $nativeOldPath = $env:Path
    Push-Location -LiteralPath $objectDir
    try {
        if ($Manifest) { $env:Path = "$sdk\bin\$sdkVersion\x64;$nativeOldPath" }
        $resources = @()
        if ($AppIcon) {
            $iconDir = Join-Path $PSScriptRoot '..\assets\icons'
            $iconRc = Join-Path $PSScriptRoot '..\windows\PreviewIcon.rc'
            & (Join-Path $sdk "bin\$sdkVersion\x64\rc.exe") /nologo /i $iconDir /i (Split-Path $iconRc) /fo PreviewIcon.res $iconRc
            if ($LASTEXITCODE -ne 0) { throw "$OutputFile icon resource compilation failed." }
            $resources += 'PreviewIcon.res'
        }
        $compileFlags = @('/nologo',"/std:$CppStandard",'/utf-8','/MT','/EHsc','/W4','/WX')
        if ($Ltcg) { $compileFlags += '/GL' }
        if ($SizeOptimized) {
            $speed = @($sourcePaths | Where-Object { [IO.Path]::GetFileName($_) -in $SpeedSources })
            $size = @($sourcePaths | Where-Object { [IO.Path]::GetFileName($_) -notin $SpeedSources })
            if ($size.Count) {
                & $cl @compileFlags @includes /O1 /c @size
                if ($LASTEXITCODE -ne 0) { throw "$OutputFile /O1 compilation failed." }
            }
            if ($speed.Count) {
                & $cl @compileFlags @includes /O2 /c @speed
                if ($LASTEXITCODE -ne 0) { throw "$OutputFile /O2 compilation failed." }
            }
            $nativeArgs = @('/nologo', "/Fe$output") + $objects + $resources + $linkArgs
        } else {
            $nativeArgs = $compileFlags + '/O2' + $includes +
                @("/Fe$output") + $sourcePaths + $resources + $linkArgs
        }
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
