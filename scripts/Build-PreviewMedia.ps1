param([Parameter(Mandatory)][string]$OutputFile)
$ErrorActionPreference = 'Stop'
. (Join-Path $PSScriptRoot 'PreviewNativeBuild.ps1')
# C++/WinRT needs standard coroutines on current MSVC/Windows SDK.
Build-PreviewNative -CppStandard "c++20" -OutputFile $OutputFile -AppIcon -Subsystem WINDOWS -Sources @(
    'media\PreviewMedia.cpp', 'media\MediaProtection.cpp', 'media\ExtendedFormats.cpp', 'media\PdfRender.cpp'
) -Libraries @(
    'ole32.lib', 'oleaut32.lib', 'uuid.lib', 'windowscodecs.lib', 'mfplat.lib', 'mfreadwrite.lib', 'mfuuid.lib',
    'ntdll.lib', 'shell32.lib', 'shcore.lib', 'windowsapp.lib', 'windows.data.pdf.lib', 'd3d11.lib'
)
