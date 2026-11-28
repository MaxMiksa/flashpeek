param(
    [Parameter(Mandatory)][string]$NshExe,
    [Parameter(Mandatory)][string]$OutputDir
)
$ErrorActionPreference = 'Stop'
$nshCommand = (Get-Item -LiteralPath $NshExe).FullName
if ([IO.Path]::GetFileName($nshCommand) -ine 'nsh.exe') { throw 'Use the official nsh.exe.' }
$nshRunner = Join-Path (Split-Path (Split-Path $nshCommand)) 'runtime\windows\nsh-windows-app.exe'
if (!(Test-Path -LiteralPath $nshRunner -PathType Leaf)) { throw 'The official prebuilt Windows runner must be present.' }
$nshLicense = Join-Path (Split-Path (Split-Path $nshCommand)) 'LICENSE-APACHE'
if (!(Test-Path -LiteralPath $nshLicense -PathType Leaf)) { throw 'The official NSH license file must be present.' }
$previewCompiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
if (!(Test-Path -LiteralPath $previewCompiler -PathType Leaf)) { throw 'The Windows .NET Framework C# compiler must be present.' }
$previewWindowsSources = @(Get-ChildItem -LiteralPath (Join-Path $PSScriptRoot '..\windows') -Filter '*.cs' -File |
    ForEach-Object FullName)
$nshOutput = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDir)
if (Test-Path -LiteralPath $nshOutput) { throw 'Choose a new output directory.' }
$nshSource = Join-Path $PSScriptRoot '..\app'
$previewVsWhere = Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Microsoft Visual Studio\Installer\vswhere.exe'
if (!(Test-Path -LiteralPath $previewVsWhere -PathType Leaf)) { throw 'Install the Visual Studio C++ Build Tools and Windows SDK.' }
$previewVs = & $previewVsWhere -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
if (!$previewVs) { throw 'Visual Studio C++ x64 Build Tools are required.' }
$previewVcVersion = (Get-Content -Raw -LiteralPath (Join-Path $previewVs 'VC\Auxiliary\Build\Microsoft.VCToolsVersion.default.txt')).Trim()
$previewVc = Join-Path $previewVs "VC\Tools\MSVC\$previewVcVersion"
$previewCl = Join-Path $previewVc 'bin\Hostx64\x64\cl.exe'
$previewSdk = (Get-ItemProperty -LiteralPath 'HKLM:\SOFTWARE\Microsoft\Windows Kits\Installed Roots').KitsRoot10
$previewSdkVersion = Get-ChildItem -LiteralPath (Join-Path $previewSdk 'Include') -Directory |
    Where-Object { $_.Name -match '^\d+\.\d+\.\d+\.\d+$' -and
        (Test-Path -LiteralPath (Join-Path $_.FullName 'um\mfreadwrite.h')) -and
        (Test-Path -LiteralPath (Join-Path $previewSdk "Lib\$($_.Name)\um\x64\mfreadwrite.lib")) } |
    Sort-Object { [version]$_.Name } -Descending | Select-Object -First 1 -ExpandProperty Name
if (!$previewSdkVersion) { throw 'A Windows SDK with x64 Media Foundation libraries is required.' }
$previewIncludes = @("/I$previewVc\include") + @('ucrt','shared','um','winrt' | ForEach-Object { "/I$previewSdk\Include\$previewSdkVersion\$_" })
$previewLibraries = @("/LIBPATH:$previewVc\lib\x64","/LIBPATH:$previewSdk\Lib\$previewSdkVersion\ucrt\x64",
    "/LIBPATH:$previewSdk\Lib\$previewSdkVersion\um\x64")
function Build-NativePreview([string]$Name, [string]$Source, [string]$Subsystem, [string[]]$Libraries) {
    $previewObject = Join-Path $nshOutput "$Name.obj"
    $previewBinary = Join-Path $nshProduct "$Name.exe"
    $previewNativeArgs = @('/nologo','/std:c++17','/O2','/MT','/EHsc','/W4','/WX') + $previewIncludes +
        @("/Fo$previewObject","/Fe$previewBinary",(Join-Path $PSScriptRoot "..\windows\$Source"),'/link',"/SUBSYSTEM:$Subsystem") +
        $previewLibraries + $Libraries
    & $previewCl @previewNativeArgs
    if ($LASTEXITCODE -ne 0) { throw "$Name compilation failed." }
    Remove-Item -LiteralPath $previewObject
}
$nshOldPath = $env:Path
Push-Location -LiteralPath $nshSource
try {
    $env:Path = "$env:SystemRoot\System32;$env:SystemRoot"
    if (Get-Command cargo,rustc -CommandType Application -ErrorAction SilentlyContinue) {
        throw 'The packaging environment must not have Rust tools on PATH.'
    }
    $nshVersion = & $nshCommand --version
    if ($LASTEXITCODE -ne 0 -or $nshVersion -notmatch '\b0\.7\.2\b') { throw "Expected NSH 0.7.2, got: $nshVersion" }
    & $nshCommand package --target windows -o $nshOutput
    if ($LASTEXITCODE -ne 0) { throw 'NSH packaging failed.' }
    $nshProduct = Join-Path $nshOutput 'BetterCodexPreview'
    $previewEntry = Join-Path $nshProduct 'BetterCodexPreview.exe'
    $previewRunner = Join-Path $nshProduct 'BetterCodexPreview.Runner.exe'
    Move-Item -LiteralPath $previewEntry -Destination $previewRunner
    Build-NativePreview 'BetterCodexPreview' 'launch\PreviewLauncher.cpp' 'WINDOWS' @('user32.lib','shell32.lib','ole32.lib','uuid.lib')
    Build-NativePreview 'PreviewHotkey' 'hotkey\PreviewHotkey.cpp' 'WINDOWS' @('user32.lib','advapi32.lib')
    $previewHost = Join-Path $nshProduct 'PreviewRequestHost.exe'
    & $previewCompiler /nologo /unsafe /warnaserror /optimize+ /codepage:65001 /target:winexe /platform:x64 /reference:System.Web.Extensions.dll "/out:$previewHost" $previewWindowsSources
    if ($LASTEXITCODE -ne 0) { throw 'PreviewRequestHost compilation failed.' }
    Build-NativePreview 'PreviewMedia' 'media\PreviewMedia.cpp' 'CONSOLE' @('ole32.lib','oleaut32.lib','uuid.lib','windowscodecs.lib','mfplat.lib','mfreadwrite.lib','mfuuid.lib')
    Copy-Item -LiteralPath $nshLicense -Destination (Join-Path $nshProduct 'NSH-LICENSE-APACHE.txt')
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot '../LICENSE') -Destination (Join-Path $nshProduct 'LICENSE.txt')
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot '../docs/CONFIG-PARSER-LICENSES.txt') -Destination $nshProduct
    'Better Codex Preview bundles the prebuilt Windows runner from NSH v0.7.2 (Longbridge, Apache-2.0). Source: https://github.com/longbridge/nsh/tree/v0.7.2' |
        Set-Content -LiteralPath (Join-Path $nshProduct 'THIRD-PARTY-NOTICE.txt') -Encoding UTF8
    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $nshZip = [IO.Compression.ZipFile]::Open((Join-Path $nshOutput 'BetterCodexPreview.zip'), [IO.Compression.ZipArchiveMode]::Update)
    try {
        $nshOldEntry = $nshZip.Entries | Where-Object Name -eq 'BetterCodexPreview.exe' | Select-Object -First 1
        $nshPrefix = $nshOldEntry.FullName
        $nshPrefix = $nshPrefix.Substring(0,$nshPrefix.Length - 'BetterCodexPreview.exe'.Length)
        $nshOldEntry.Delete()
        foreach ($previewProgram in 'BetterCodexPreview.exe','BetterCodexPreview.Runner.exe') {
            [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($nshZip,(Join-Path $nshProduct $previewProgram),$nshPrefix+$previewProgram) | Out-Null
        }
        foreach ($nshDoc in 'NSH-LICENSE-APACHE.txt','LICENSE.txt','CONFIG-PARSER-LICENSES.txt','THIRD-PARTY-NOTICE.txt','PreviewHotkey.exe','PreviewRequestHost.exe','PreviewMedia.exe') {
            [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($nshZip,(Join-Path $nshProduct $nshDoc),$nshPrefix+$nshDoc) | Out-Null
        }
    } finally { $nshZip.Dispose() }
} finally {
    Pop-Location
    $env:Path = $nshOldPath
}
