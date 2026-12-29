[CmdletBinding()]
param(
    [switch]$CoreTestsOnly,
    [switch]$Phase2TestsOnly,
    [switch]$Phase3TestsOnly,
    [switch]$Phase4TestsOnly,
    [string]$OutputDir,
    [switch]$PackageZip,
    [switch]$EnableDevPreview
)

$ErrorActionPreference = 'Stop'
$testModes = @($CoreTestsOnly, $Phase2TestsOnly, $Phase3TestsOnly, $Phase4TestsOnly | Where-Object { $_ })
if ($testModes.Count -gt 1) { throw 'Choose only one native test target.' }
if ($PackageZip -and $testModes.Count) { throw '-PackageZip requires the full native app build.' }
if ($EnableDevPreview -and $testModes.Count) { throw '-EnableDevPreview requires the full native app build.' }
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
    $sources += @('..\native\ui\ChromeLayout.cpp', '..\native\ui\D2DContext.cpp',
        '..\native\ui\MarkdownRenderer.cpp', '..\native\core\MarkdownParser.cpp', '..\native\core\FileInspector.cpp',
        '..\native\ui\TextRenderer.cpp', '..\native\ui\ImageRenderer.cpp', '..\native\ui\SvgRaster.cpp',
        '..\native\ui\UiInput.cpp', '..\native\ui\RichSupport.cpp', '..\native\ui\MediaRenderer.cpp',
        '..\native\ui\TableRenderer.cpp', '..\native\core\DelimitedParser.cpp', '..\native\ui\TopOverlay.cpp', '..\native\ui\PreviewLayout.cpp')
    $libraries += 'windowscodecs.lib'
} else {
    $name = 'FlashPeek.exe'
    $subsystem = 'WINDOWS'
    if (!$OutputDir) { $OutputDir = Join-Path $PSScriptRoot '..\dist\native' }
    $uiDir = Join-Path $nativeRoot 'ui'
    if (!(Test-Path -LiteralPath $uiDir -PathType Container)) { throw 'The native UI sources are not present.' }
    $uiSources = @(Get-ChildItem -LiteralPath $uiDir -Filter '*.cpp' -File)
    if (!$uiSources.Count) { throw 'The native UI sources are not present.' }
    if (!$EnableDevPreview) { $uiSources = @($uiSources | Where-Object Name -ne 'DevPreview.cpp') }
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
# Keep rendering, scanning, pixel processing and decompression on the speed profile.
# Other translation units (CLI/resident setup, updater, layout, etc.) use /O1.
$speedSources = @('D2DContext.cpp', 'Deflate.cpp', 'FolderArchive.cpp', 'OfficeParser.cpp', 'DelimitedParser.cpp', 'FileInspector.cpp',
    'ImageRenderer.cpp', 'MarkdownParser.cpp', 'MarkdownRenderer.cpp', 'MediaRenderer.cpp',
    'PdfPageText.cpp', 'PdfRenderer.cpp', 'Phase3Views.cpp', 'PreviewWindow.cpp', 'RichSupport.cpp',
    'SvgRaster.cpp', 'TableRenderer.cpp', 'TextRenderer.cpp', 'TopOverlay.cpp', 'DevPreview.cpp')
$oldOptions = @{}
foreach ($key in @('CL', '_CL_', 'LINK', '_LINK_')) {
    $oldOptions[$key] = [Environment]::GetEnvironmentVariable($key, 'Process')
}
try {
    $env:CL = '/DUNICODE /D_UNICODE /DNOMINMAX'
    $env:LINK = '/WX'
    $env:_CL_ = $null
    $env:_LINK_ = $null
    $codecDir = if ($env:FLASHPEEK_CODECS) { $env:FLASHPEEK_CODECS } else { Join-Path $PSScriptRoot '..\dist\vcpkg\installed\x64-windows-static' }
    $codecs = $env:FLASHPEEK_CODECS -or (Test-Path -LiteralPath (Join-Path $codecDir 'lib\archive.lib'))
    if ($codecs) {
        $codecDir = (Resolve-Path -LiteralPath $codecDir -ErrorAction Stop).Path
        $env:CL += ' /DFP_CODECS /I"' + $codecDir + '\include"'
        $libraries += Join-Path $codecDir 'lib\deflatestatic.lib'
        Write-Output "Static preview codecs: $codecDir"
    } else {
        Write-Warning 'Building with system decoders. Run scripts\Install-PreviewCodecs.ps1 for static preview codecs.'
    }
    if (!$CoreTestsOnly -and !$Phase3TestsOnly) {
        $workerLibraries = @('ole32.lib', 'oleaut32.lib', 'runtimeobject.lib', 'mfplat.lib', 'mfreadwrite.lib', 'mfuuid.lib',
            'windowscodecs.lib', 'd3d11.lib', 'shcore.lib', 'Windows.Data.Pdf.lib', 'dwrite.lib', 'gdi32.lib', 'user32.lib')
        if ($codecs) {
            foreach ($lib in 'archive','bz2','lzma','zs','lunasvg','plutovg') {
                $workerLibraries += Join-Path $codecDir "lib\$lib.lib"
            }
            $workerLibraries += 'bcrypt.lib'
        }
        Build-PreviewNative -OutputFile (Join-Path $targetDir 'FlashPeekWorker.exe') `
            -Sources @('..\native\worker\WorkerMain.cpp', '..\native\core\PdfPageText.cpp', '..\native\core\Deflate.cpp') `
            -Subsystem 'CONSOLE' -Libraries $workerLibraries -CppStandard 'c++20' -Ltcg:$release `
            -SizeOptimized:$release -SpeedSources @('WorkerMain.cpp', 'PdfPageText.cpp', 'Deflate.cpp')
    }
    if ($Phase4TestsOnly) { $env:CL += ' /DFLASHPEEK_LAYOUT_TESTS' }
    if ($EnableDevPreview) { $env:CL += ' /DFLASHPEEK_ENABLE_DEV_PREVIEW' }
    Build-PreviewNative -OutputFile $output -Sources $sources -Subsystem $subsystem -Libraries $libraries -CppStandard 'c++20' `
        -AppIcon:$release -DesignTokens -Ltcg:$release -SizeOptimized:$release -SpeedSources $speedSources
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
    $zip = Join-Path $targetDir 'FlashPeek-Native.zip'
    $tmpZip = Join-Path $targetDir ('.flashpeek-portable-' + [Guid]::NewGuid().ToString('N') + '.zip')
    try {
        $archive = [IO.Compression.ZipFile]::Open($tmpZip, [IO.Compression.ZipArchiveMode]::Create)
        try {
            if ($codecs) {
                foreach ($port in 'libarchive','liblzma','bzip2','zlib','libdeflate','lunasvg','plutovg') {
                    [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                        $archive, (Join-Path $codecDir "share\$port\copyright"), "licenses/$port.txt", [IO.Compression.CompressionLevel]::Optimal)
                }
            }
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $archive, (Join-Path $repoRoot 'assets\icons\ICON-LICENSE.txt'), 'licenses/ICON-LICENSE.txt', [IO.Compression.CompressionLevel]::Optimal)
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $archive, (Join-Path $repoRoot 'THIRD-PARTY-NOTICES.md'), 'THIRD-PARTY-NOTICES.md', [IO.Compression.CompressionLevel]::Optimal)
            foreach ($file in @($output, (Join-Path $targetDir 'FlashPeekWorker.exe'))) {
                [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                    $archive, $file, [IO.Path]::GetFileName($file), [IO.Compression.CompressionLevel]::Optimal)
            }
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $archive, (Join-Path $repoRoot 'LICENSE'), 'LICENSE.txt', [IO.Compression.CompressionLevel]::Optimal)
            [void][IO.Compression.ZipFileExtensions]::CreateEntryFromFile(
                $archive, (Join-Path $repoRoot 'windows\START-HERE.txt'), 'START-HERE.txt', [IO.Compression.CompressionLevel]::Optimal)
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
