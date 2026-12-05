param(
    [Parameter(Mandatory)][string]$NshExe,
    [Parameter(Mandatory)][string]$OutputDir,
    [string]$FeedUrl = 'https://github.com/MaxMiksa/flashpeek/releases/latest/download/flashpeek-update.json',
    [ValidatePattern('^[A-Za-z0-9-]+$')][string]$Channel = 'stable'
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
$previewIconDir = Join-Path $PSScriptRoot '..\assets\icons'
$previewIcon = (Get-Item -LiteralPath (Join-Path $previewIconDir 'preview.ico')).FullName
$previewIconFiles = 'preview.ico','preview-light.ico','preview-dark.ico'
$previewVersion = (Get-Content -Raw -LiteralPath (Join-Path $nshSource 'nsh.json') | ConvertFrom-Json).version
if ($previewVersion -cnotmatch '\A(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)\.(0|[1-9][0-9]*)(?:-[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?(?:\+[0-9A-Za-z-]+(?:\.[0-9A-Za-z-]+)*)?\z') { throw 'app/nsh.json must contain a semantic version.' }
$previewFeed = $null
if (![uri]::TryCreate($FeedUrl, [UriKind]::Absolute, [ref]$previewFeed) -or
    $previewFeed.Scheme -ne 'https' -or !$previewFeed.Host -or $previewFeed.UserInfo) { throw 'The installed feed must be an HTTPS URL.' }
$previewIscc = Get-Command ISCC.exe -CommandType Application -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Source
if (!$previewIscc) {
    $previewIscc = @(
        (Join-Path ([Environment]::GetEnvironmentVariable('ProgramFiles(x86)')) 'Inno Setup 6\ISCC.exe')
        (Join-Path $env:ProgramFiles 'Inno Setup 6\ISCC.exe')
        (Join-Path $env:LOCALAPPDATA 'Programs\Inno Setup 6\ISCC.exe')
    ) | Where-Object { Test-Path -LiteralPath $_ -PathType Leaf } | Select-Object -First 1
}
. (Join-Path $PSScriptRoot 'PreviewNativeBuild.ps1')
$nshOldPath = $env:Path
Push-Location -LiteralPath $nshSource
try {
    $env:Path = "$env:SystemRoot\System32;$env:SystemRoot"
    if (Get-Command cargo,rustc -CommandType Application -ErrorAction SilentlyContinue) {
        throw 'The packaging environment must not have Rust tools on PATH.'
    }
    $nshVersion = & $nshCommand --version
    if ($LASTEXITCODE -ne 0 -or $nshVersion -notmatch '\b0\.8\.1\b') { throw "Expected NSH 0.8.1, got: $nshVersion" }
    & $nshCommand package --target windows -o $nshOutput
    if ($LASTEXITCODE -ne 0) { throw 'NSH packaging failed.' }
    $nshProduct = Join-Path $nshOutput 'FlashPeek'
    $previewEntry = Join-Path $nshProduct 'FlashPeek.exe'
    $previewRunner = Join-Path $nshProduct 'FlashPeek.Runner.exe'
    Move-Item -LiteralPath $previewEntry -Destination $previewRunner
    # NSH 0.8.1 honors the child-only NSH_APP_DIR override. Keep the normal
    # bundle untouched; the launcher starts the alternate without a file
    # argument and delivers the request to that child's window by PID.
    $independentBundle = Join-Path $nshProduct 'nsh-independent'
    Copy-Item -LiteralPath (Join-Path $nshProduct 'nsh') -Destination $independentBundle -Recurse
    $independentManifest = Join-Path $independentBundle 'app.json'
    $independentConfig = Get-Content -Raw -LiteralPath $independentManifest | ConvertFrom-Json
    if ($independentConfig.singleInstance -ne $true) { throw 'Expected an NSH single-instance bundle.' }
    $independentConfig.singleInstance = $false
    [IO.File]::WriteAllText($independentManifest, ($independentConfig | ConvertTo-Json -Depth 32 -Compress))
    Build-PreviewNative -OutputFile $previewEntry -AppIcon -Sources 'launch\PreviewLauncher.cpp' -Subsystem WINDOWS -Libraries @('user32.lib','shell32.lib','advapi32.lib','ole32.lib','uuid.lib') -Manifest 'launch\PreviewLauncher.manifest'
    Build-PreviewNative -OutputFile (Join-Path $nshProduct 'FlashPeekFocus.exe') -Sources 'launch\FileActionFocus.cpp' -Subsystem WINDOWS -Libraries @('user32.lib','shell32.lib')
    Build-PreviewNative -OutputFile (Join-Path $nshProduct 'FlashPeekHotkey.exe') -AppIcon -Sources 'hotkey\PreviewHotkey.cpp' -Subsystem WINDOWS -Libraries @('user32.lib','advapi32.lib','shell32.lib','gdi32.lib') -Manifest 'hotkey\PreviewHotkey.manifest'
    $previewHost = Join-Path $nshProduct 'FlashPeekRequestHost.exe'
    $previewVersionSource = Join-Path $nshOutput 'PreviewBuild.g.cs'
    try {
        "internal static class PreviewBuild { internal const string Version = `"$previewVersion`"; }" |
            Set-Content -LiteralPath $previewVersionSource -Encoding Ascii
        & $previewCompiler /nologo /unsafe /warnaserror /optimize+ /codepage:65001 /target:winexe /platform:x64 /reference:System.Web.Extensions.dll /reference:System.IO.Compression.dll "/win32icon:$previewIcon" "/out:$previewHost" $previewWindowsSources $previewVersionSource
        if ($LASTEXITCODE -ne 0) { throw 'FlashPeekRequestHost compilation failed.' }
    } finally { Remove-Item -LiteralPath $previewVersionSource -ErrorAction SilentlyContinue }
    $previewUpdater = Join-Path $nshProduct 'FlashPeekUpdater.exe'
    $previewUpdaterSources = @(Get-ChildItem -LiteralPath (Join-Path $PSScriptRoot '..\updater') -Filter '*.cs' -File | ForEach-Object FullName)
    & $previewCompiler /nologo /warnaserror /optimize+ /codepage:65001 /target:exe /platform:x64 /reference:System.Web.Extensions.dll "/win32icon:$previewIcon" "/out:$previewUpdater" $previewUpdaterSources
    if ($LASTEXITCODE -ne 0) { throw 'FlashPeekUpdater compilation failed.' }
    & (Join-Path $PSScriptRoot 'Build-PreviewMedia.ps1') -OutputFile (Join-Path $nshProduct 'FlashPeekMedia.exe')
    Copy-Item -LiteralPath $nshLicense -Destination (Join-Path $nshProduct 'NSH-LICENSE-APACHE.txt')
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot '../LICENSE') -Destination (Join-Path $nshProduct 'LICENSE.txt')
    Copy-Item -LiteralPath (Join-Path $PSScriptRoot '../docs/CONFIG-PARSER-LICENSES.txt') -Destination $nshProduct
    foreach ($previewAsset in ($previewIconFiles + 'ICON-LICENSE.txt')) {
        Copy-Item -LiteralPath (Join-Path $previewIconDir $previewAsset) -Destination $nshProduct
    }
    'FlashPeek bundles the prebuilt Windows runner from NSH v0.8.1 (Longbridge, Apache-2.0). Source: https://github.com/longbridge/nsh/tree/v0.8.1' |
        Set-Content -LiteralPath (Join-Path $nshProduct 'THIRD-PARTY-NOTICE.txt') -Encoding UTF8
    Add-Type -AssemblyName System.IO.Compression
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $nshZip = [IO.Compression.ZipFile]::Open((Join-Path $nshOutput 'FlashPeek.zip'), [IO.Compression.ZipArchiveMode]::Update)
    try {
        $nshOldEntry = $nshZip.Entries | Where-Object Name -eq 'FlashPeek.exe' | Select-Object -First 1
        $nshPrefix = $nshOldEntry.FullName
        $nshPrefix = $nshPrefix.Substring(0,$nshPrefix.Length - 'FlashPeek.exe'.Length)
        $nshOldEntry.Delete()
        foreach ($previewProgram in 'FlashPeek.exe','FlashPeek.Runner.exe') {
            [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($nshZip,(Join-Path $nshProduct $previewProgram),$nshPrefix+$previewProgram) | Out-Null
        }
        foreach ($independentFile in Get-ChildItem -LiteralPath $independentBundle -File -Recurse) {
            $independentEntry = $independentFile.FullName.Substring($nshProduct.Length + 1).Replace('\','/')
            [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($nshZip,$independentFile.FullName,$nshPrefix+$independentEntry) | Out-Null
        }
        foreach ($previewFile in ($previewIconFiles + 'NSH-LICENSE-APACHE.txt','LICENSE.txt','CONFIG-PARSER-LICENSES.txt','THIRD-PARTY-NOTICE.txt','ICON-LICENSE.txt','FlashPeekHotkey.exe','FlashPeekRequestHost.exe','FlashPeekFocus.exe','FlashPeekMedia.exe','FlashPeekUpdater.exe')) {
            [IO.Compression.ZipFileExtensions]::CreateEntryFromFile($nshZip,(Join-Path $nshProduct $previewFile),$nshPrefix+$previewFile) | Out-Null
        }
    } finally { $nshZip.Dispose() }
} finally {
    Pop-Location
    $env:Path = $nshOldPath
}

# Keep the installer input outside the portable tree and never add it to FlashPeek.zip.
$previewInstallerInput = New-Item -ItemType Directory -Path (Join-Path $nshOutput 'installer-input')
@{ mode = 'installed'; version = $previewVersion; channel = $Channel; feedUrl = $previewFeed.AbsoluteUri } |
    ConvertTo-Json -Compress | Set-Content -LiteralPath (Join-Path $previewInstallerInput.FullName 'install-manifest.json') -Encoding UTF8
$previewIss = Join-Path $nshOutput 'FlashPeek.iss'
$previewTemplate = Get-Content -Raw -LiteralPath (Join-Path $PSScriptRoot 'Preview.iss')
$previewTemplate.Replace('@FLASHPEEK_VERSION@', $previewVersion) | Set-Content -LiteralPath $previewIss -Encoding UTF8
if ($previewIscc) {
    & $previewIscc $previewIss
    if ($LASTEXITCODE -ne 0) { throw 'FlashPeek-Setup compilation failed.' }
} else {
    Write-Host 'Inno Setup (ISCC.exe) not found. FlashPeek.zip and FlashPeek.iss are ready; compile FlashPeek.iss with Inno Setup 6 to create FlashPeek-Setup.exe.'
}
