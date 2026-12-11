[CmdletBinding()]
param(
    [switch]$CoreTestsOnly,
    [switch]$Phase2TestsOnly,
    [switch]$Phase3TestsOnly,
    [switch]$Phase4TestsOnly,
    [string]$OutputDir,
    [switch]$PackageZip
)

$ErrorActionPreference = 'Stop'
$testModes = @($CoreTestsOnly, $Phase2TestsOnly, $Phase3TestsOnly, $Phase4TestsOnly | Where-Object { $_ })
if ($testModes.Count -gt 1) { throw 'Choose only one native test target.' }
if ($PackageZip -and $testModes.Count) { throw '-PackageZip requires the full native app build.' }
. (Join-Path $PSScriptRoot 'PreviewNativeBuild.ps1')

$nativeRoot = Join-Path $PSScriptRoot '..\native'
$coreSources = @(Get-ChildItem -LiteralPath (Join-Path $nativeRoot 'core') -Filter '*.cpp' -File)
$sources = @()
$libraries = @('user32.lib', 'shell32.lib', 'advapi32.lib', 'ole32.lib', 'oleaut32.lib', 'uuid.lib', 'shlwapi.lib')
$phase3Sources = @('Phase3Tests.cpp', 'SqliteParser.cpp', 'NotebookParser.cpp', 'GraphvizParser.cpp',
    'OfficeParser.cpp', 'HostProtocolV1.cpp', 'Deflate.cpp')
$phase4Sources = @('Phase4Tests.cpp', 'SourceWatcher.cpp', 'Updater.cpp', 'HostProtocolV1.cpp', 'NotebookParser.cpp',
    'DesignTokens.cpp', 'YogaLayout.cpp')
if ($CoreTestsOnly) {
    $name = 'CoreTests.exe'
    $subsystem = 'CONSOLE'
    if (!$OutputDir) { $OutputDir = Join-Path $PSScriptRoot '..\dist\native-tests' }
    $coreSources = @($coreSources | Where-Object Name -NotIn ($phase3Sources + $phase4Sources + @('Phase2Tests.cpp', 'PdfPageText.cpp')))
} elseif ($Phase2TestsOnly) {
    $name = 'Phase2Tests.exe'
    $subsystem = 'CONSOLE'
    if (!$OutputDir) { $OutputDir = Join-Path $PSScriptRoot '..\dist\native-tests' }
    $coreSources = @($coreSources | Where-Object Name -In @(
        'Phase2Tests.cpp', 'MarkdownParser.cpp', 'DelimitedParser.cpp', 'FolderArchive.cpp',
        'FileInspector.cpp', 'PdfPageText.cpp', 'Deflate.cpp'))
} elseif ($Phase3TestsOnly) {
    $name = 'Phase3Tests.exe'
    $subsystem = 'CONSOLE'
    if (!$OutputDir) { $OutputDir = Join-Path $PSScriptRoot '..\dist\native-tests' }
    $coreSources = @($coreSources | Where-Object Name -In $phase3Sources)
    $libraries += 'xmllite.lib'
} elseif ($Phase4TestsOnly) {
    $name = 'Phase4Tests.exe'
    $subsystem = 'CONSOLE'
    if (!$OutputDir) { $OutputDir = Join-Path $PSScriptRoot '..\dist\native-tests' }
    $coreSources = @($coreSources | Where-Object Name -In $phase4Sources)
    $sources += '..\native\ui\ChromeLayout.cpp'
    $libraries += 'windowscodecs.lib'
} else {
    $name = 'FlashPeek.exe'
    $subsystem = 'WINDOWS'
    if (!$OutputDir) { $OutputDir = Join-Path $PSScriptRoot '..\dist\native' }
    $uiDir = Join-Path $nativeRoot 'ui'
    if (!(Test-Path -LiteralPath $uiDir -PathType Container)) { throw 'The native UI sources are not present.' }
    $uiSources = @(Get-ChildItem -LiteralPath $uiDir -Filter '*.cpp' -File)
    if (!$uiSources.Count) { throw 'The native UI sources are not present.' }
    $sources += @($uiSources | ForEach-Object { "..\native\ui\$($_.Name)" })
    $coreSources = @($coreSources | Where-Object Name -NotLike '*Tests.cpp')
    $libraries += @('gdi32.lib', 'dwmapi.lib', 'windowscodecs.lib', 'uxtheme.lib', 'xmllite.lib')
}
$sources += @($coreSources | ForEach-Object { "..\native\core\$($_.Name)" })
if (!$CoreTestsOnly -and !$Phase3TestsOnly) { $sources += '..\native\worker\WorkerClient.cpp' }
$targetDir = [IO.Directory]::CreateDirectory(
    $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath($OutputDir)).FullName
$output = Join-Path $targetDir $name

# The shared builder supplies SDK/toolchain discovery and the standard warning flags.
# CL prepends compiler options; LINK prepends linker options.
$release = !$testModes.Count
$oldOptions = @{}
foreach ($key in @('CL', '_CL_', 'LINK', '_LINK_')) {
    $oldOptions[$key] = [Environment]::GetEnvironmentVariable($key, 'Process')
}
try {
    $env:CL = '/DUNICODE /D_UNICODE /DNOMINMAX'
    $env:LINK = '/WX'
    $env:_CL_ = $null
    $env:_LINK_ = $null
    if (!$CoreTestsOnly -and !$Phase3TestsOnly) {
        $workerLibraries = @('ole32.lib', 'oleaut32.lib', 'runtimeobject.lib', 'mfplat.lib', 'mfreadwrite.lib', 'mfuuid.lib',
            'windowscodecs.lib', 'd3d11.lib', 'shcore.lib', 'Windows.Data.Pdf.lib', 'dwrite.lib', 'gdi32.lib', 'user32.lib')
        Build-PreviewNative -OutputFile (Join-Path $targetDir 'FlashPeekWorker.exe') `
            -Sources @('..\native\worker\WorkerMain.cpp', '..\native\core\PdfPageText.cpp', '..\native\core\Deflate.cpp') -Subsystem 'CONSOLE' -Libraries $workerLibraries -CppStandard 'c++20' -Ltcg:$release
    }
    Build-PreviewNative -OutputFile $output -Sources $sources -Subsystem $subsystem -Libraries $libraries -CppStandard 'c++20' `
        -AppIcon:$release -DesignTokens -Yoga:($Phase4TestsOnly -or $release) -Ltcg:$release
} finally {
    foreach ($key in $oldOptions.Keys) {
        [Environment]::SetEnvironmentVariable($key, $oldOptions[$key], 'Process')
    }
}
if ($testModes.Count) {
    if ($Phase2TestsOnly) { & $output (Join-Path $PSScriptRoot '..\README.md') }
    elseif ($Phase4TestsOnly) { & $output (Join-Path $nativeRoot 'theme\design-tokens.json') }
    else { & $output }
    if ($LASTEXITCODE -ne 0) { throw "$name failed." }
} elseif ($PackageZip) {
    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $repoRoot = Join-Path $PSScriptRoot '..'
    $iconDir = Join-Path $repoRoot 'assets\icons'
    $icons = @(Get-ChildItem -LiteralPath $iconDir -Filter 'preview*.ico' -File)
    if (!$icons.Count) { throw 'The portable preview icons are not present.' }
    $zip = Join-Path $targetDir 'FlashPeek-Native.zip'
    $tmpZip = Join-Path $targetDir ('.flashpeek-portable-' + [Guid]::NewGuid().ToString('N') + '.zip')
    try {
        $archive = [IO.Compression.ZipFile]::Open($tmpZip, [IO.Compression.ZipArchiveMode]::Create)
        try {
            foreach ($file in @($output, (Join-Path $targetDir 'FlashPeekWorker.exe')) + $icons.FullName) {
                [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                    $archive, $file, [IO.Path]::GetFileName($file), [IO.Compression.CompressionLevel]::Optimal)
            }
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $archive, (Join-Path $repoRoot 'LICENSE'), 'LICENSE.txt', [IO.Compression.CompressionLevel]::Optimal)
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $archive, (Join-Path $nativeRoot 'third_party\yoga\LICENSE'), 'Yoga-LICENSE.txt',
                [IO.Compression.CompressionLevel]::Optimal)
        } finally {
            $archive.Dispose()
        }
        if ([IO.File]::Exists($zip)) {
            [IO.File]::Replace($tmpZip, $zip, [System.Management.Automation.Language.NullString]::Value)
        }
        else { [IO.File]::Move($tmpZip, $zip) }
        Write-Output "Portable ZIP: $zip"
    } finally {
        if ([IO.File]::Exists($tmpZip)) { [IO.File]::Delete($tmpZip) }
    }
}
