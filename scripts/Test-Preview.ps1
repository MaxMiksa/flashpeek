[CmdletBinding(DefaultParameterSetName = 'NSH')]
param(
    [Parameter(Mandatory, ParameterSetName = 'NSH')][string]$NshExe,
    [Parameter(Mandatory, ParameterSetName = 'Package')][string]$PackageDir,
    [Parameter(Mandatory, ParameterSetName = 'Native')][switch]$NativeOnly,
    [Parameter(ParameterSetName = 'NSH')]
    [Parameter(ParameterSetName = 'Package')]
    [switch]$ProductRegressionsOnly,
    [switch]$KeepTestRoot
)
$ErrorActionPreference = 'Stop'
$previewCompiler = Join-Path $env:WINDIR 'Microsoft.NET\Framework64\v4.0.30319\csc.exe'
$windows = Join-Path $PSScriptRoot '..\windows'
$updater = Join-Path $PSScriptRoot '..\updater'
$testRoot = (New-Item -ItemType Directory -Path (Join-Path ([IO.Path]::GetTempPath()) ('flashpeek-tests-' + [guid]::NewGuid().ToString('N')))).FullName
$testsPassed = $false
try {
    function Invoke-PreviewNativeTests {
        param([switch]$BuildExecutables)
        . (Join-Path $PSScriptRoot 'PreviewNativeBuild.ps1')
        $trayMenu = Join-Path $testRoot 'TrayMenuTests.exe'
        Build-PreviewNative -OutputFile $trayMenu -Sources 'hotkey\TrayMenuTests.cpp' -Subsystem CONSOLE -Libraries @('kernel32.lib')
        & $trayMenu
        if ($LASTEXITCODE -ne 0) { throw 'TrayMenuTests failed.' }
        $smartResidency = Join-Path $testRoot 'SmartResidencyTests.exe'
        Build-PreviewNative -OutputFile $smartResidency -Sources 'hotkey\SmartResidencyTests.cpp' -Subsystem CONSOLE -Libraries @('kernel32.lib')
        & $smartResidency
        if ($LASTEXITCODE -ne 0) { throw 'SmartResidencyTests failed.' }
        $hotkey = Join-Path $testRoot 'HotkeyTests.exe'
        Build-PreviewNative -OutputFile $hotkey -Sources 'hotkey\HotkeyTests.cpp' -Subsystem CONSOLE -Libraries @('kernel32.lib','user32.lib')
        & $hotkey $testRoot
        if ($LASTEXITCODE -ne 0) { throw 'HotkeyTests failed.' }
        & $hotkey $testRoot --check-persisted
        if ($LASTEXITCODE -ne 0) { throw 'HotkeyTests persistence check failed.' }
        $launcher = Join-Path $testRoot 'LauncherTests.exe'
        Build-PreviewNative -OutputFile $launcher -Sources 'tests\LauncherTests.cpp' -Subsystem CONSOLE -Libraries @('user32.lib','shell32.lib')
        & $launcher
        if ($LASTEXITCODE -ne 0) { throw 'LauncherTests failed.' }
        $nativeOptions = Join-Path $testRoot 'NativeOptionsTests.exe'
        Build-PreviewNative -OutputFile $nativeOptions -Sources 'launch\NativeOptionsTests.cpp' -Subsystem CONSOLE -Libraries @('shell32.lib')
        & $nativeOptions
        if ($LASTEXITCODE -ne 0) { throw 'NativeOptionsTests failed.' }
        if ($BuildExecutables) {
            Build-PreviewNative -OutputFile (Join-Path $testRoot 'FlashPeek.exe') -AppIcon -Sources 'launch\PreviewLauncher.cpp' -Subsystem WINDOWS -Libraries @('user32.lib','shell32.lib','advapi32.lib','ole32.lib','uuid.lib') -Manifest 'launch\PreviewLauncher.manifest'
            Build-PreviewNative -OutputFile (Join-Path $testRoot 'FlashPeekHotkey.exe') -AppIcon -Sources 'hotkey\PreviewHotkey.cpp' -Subsystem WINDOWS -Libraries @('user32.lib','advapi32.lib','shell32.lib','gdi32.lib') -Manifest 'hotkey\PreviewHotkey.manifest'
        }
    }
    if ($PSCmdlet.ParameterSetName -eq 'Native') {
        Invoke-PreviewNativeTests -BuildExecutables
        $testsPassed = $true
        return
    }
    if ($PSCmdlet.ParameterSetName -eq 'NSH') {
        if (!$ProductRegressionsOnly) {
            $nsh = (Get-Item -LiteralPath $NshExe).FullName
            Push-Location -LiteralPath (Join-Path $PSScriptRoot '..\app')
            try {
                & $nsh check
                if ($LASTEXITCODE -ne 0) { throw 'NSH check failed.' }
            } finally { Pop-Location }
        }
        $media = Join-Path $testRoot 'FlashPeekMedia.exe'
        & (Join-Path $PSScriptRoot 'Build-PreviewMedia.ps1') -OutputFile $media
    } else {
        $media = Join-Path (Get-Item -LiteralPath $PackageDir).FullName 'FlashPeekMedia.exe'
        if (!(Test-Path -LiteralPath $media -PathType Leaf)) { throw 'Build FlashPeek first; pass the unpacked FlashPeek product directory.' }
    }
    $versionSource = Join-Path $testRoot 'PreviewBuild.g.cs'
    $version = (Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot '..\app\nsh.json') | ConvertFrom-Json).version
    if ($version -cnotmatch '^[0-9A-Za-z.+-]+$') { throw 'Invalid FlashPeek version.' }
    "internal static class PreviewBuild { internal const string Version = `"$version`"; }" |
        Set-Content -LiteralPath $versionSource -Encoding Ascii
    if (!$ProductRegressionsOnly) {
        Invoke-PreviewNativeTests -BuildExecutables:($PSCmdlet.ParameterSetName -eq 'NSH')
        if ($PSCmdlet.ParameterSetName -eq 'NSH') {
            $hostSources = @(Get-ChildItem -LiteralPath $windows -Filter '*.cs' -File | ForEach-Object FullName)
            $hostOutput = Join-Path $testRoot 'FlashPeekRequestHost.exe'
            & $previewCompiler /nologo /unsafe /warnaserror /optimize+ /codepage:65001 /target:winexe /platform:x64 /reference:System.Web.Extensions.dll /reference:System.IO.Compression.dll "/out:$hostOutput" $hostSources $versionSource
            if ($LASTEXITCODE -ne 0) { throw 'FlashPeekRequestHost compilation failed.' }
        }
    }
    if ($PSCmdlet.ParameterSetName -eq 'Package') {
        & (Join-Path $PSScriptRoot 'Test-PreviewCliPipes.ps1') -PackageDir $PackageDir
    } elseif (!$ProductRegressionsOnly) {
        & (Join-Path $PSScriptRoot 'Test-PreviewCliPipes.ps1') -PackageDir $testRoot
    }
    foreach ($suite in @(
        @{ Main = 'RequestTests'; Directory = $windows; Source = 'tests\RequestTests.cs'; Extra = @($versionSource, (Join-Path $windows 'tests\CatalogTests.cs'), (Join-Path $windows 'tests\ProductRegressions.cs'), (Join-Path $windows 'tests\BackendFeatureTests.cs')); Args = @($testRoot, $media) }
        @{ Main = 'UpdaterTests'; Directory = $updater; Source = 'tests\UpdaterTests.cs'; Extra = @(); Args = @($testRoot) }
    )) {
        if ($ProductRegressionsOnly -and $suite.Main -ne 'RequestTests') { continue }
        $exe = Join-Path $testRoot ($suite.Main + '.exe')
        $sources = @(Get-ChildItem -LiteralPath $suite.Directory -Filter '*.cs' -File | ForEach-Object FullName)
        $sources += @(Join-Path $suite.Directory $suite.Source) + $suite.Extra
        & $previewCompiler /nologo /unsafe /warnaserror /optimize+ /debug:pdbonly /codepage:65001 /target:exe /platform:x64 /reference:System.Web.Extensions.dll /reference:System.Drawing.dll /reference:System.IO.Compression.dll "/main:$($suite.Main)" "/out:$exe" $sources
        if ($LASTEXITCODE -ne 0) { throw "$($suite.Main) compilation failed." }
        $testArgs = $suite.Args
        if ($ProductRegressionsOnly) { $testArgs = @('--product-regressions') + $testArgs }
        & $exe @testArgs
        if ($LASTEXITCODE -ne 0) { throw "$($suite.Main) failed." }
    }
    $testsPassed = $true
} finally {
    if ($testsPassed -and -not $KeepTestRoot) {
        try {
            Remove-Item -LiteralPath $testRoot -Recurse -Force -ErrorAction SilentlyContinue
        } catch {
            # Cleanup is best-effort and must not change the test result.
        }
    } else {
        Write-Host "Offline test workspace: $testRoot"
    }
}
