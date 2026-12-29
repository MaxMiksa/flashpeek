# Legacy Setup releases only. Native releases use the portable FlashPeek.zip.
param(
    [string]$Version,
    [string]$InstallDir,
    [switch]$NoPath,
    [switch]$NoHotkey,
    [switch]$NoRun
)

function ConvertTo-FlashPeekVersion {
    param([string]$Version)

    if ([string]::IsNullOrWhiteSpace($Version)) { return '' }
    if ($Version -notmatch '\Av?([0-9]+\.[0-9]+\.[0-9]+)\z') {
        throw 'Invalid FlashPeek version. Use a version such as 0.2.6 or v0.2.6.'
    }
    return $Matches[1]
}

function Get-FlashPeekMetadataUrl {
    param([string]$Version)

    $releaseBase = 'https://github.com/MaxMiksa/flashpeek/releases'
    $tagVersion = ConvertTo-FlashPeekVersion $Version
    if ($tagVersion) { return "$releaseBase/download/v$tagVersion/flashpeek-update.json" }
    return "$releaseBase/latest/download/flashpeek-update.json"
}

function ConvertTo-FlashPeekRelease {
    param([string]$Json, [string]$Version)

    if ($Json -notmatch '\A\s*\{') { throw 'FlashPeek release metadata must be a JSON object.' }
    try {
        $release = ConvertFrom-Json -InputObject $Json -ErrorAction Stop
    } catch {
        throw 'FlashPeek release metadata is not valid JSON.'
    }
    foreach ($field in 'version', 'sha256', 'installerUrl') {
        $property = $release.PSObject.Properties[$field]
        if ($null -eq $property -or $property.Value -isnot [string] -or
            [string]::IsNullOrWhiteSpace($property.Value)) {
            throw "FlashPeek release metadata is missing a valid $field."
        }
    }
    $releaseVersion = ConvertTo-FlashPeekVersion $release.version
    $requestedVersion = ConvertTo-FlashPeekVersion $Version
    if ($requestedVersion -and $releaseVersion -ne $requestedVersion) {
        throw "FlashPeek release metadata reports version $releaseVersion; expected $requestedVersion."
    }
    if ($release.sha256 -notmatch '\A[0-9a-fA-F]{64}\z') {
        throw 'FlashPeek release metadata has an invalid SHA256 hash.'
    }

    # Accept the official asset, including percent-encoded path characters,
    # but not encoded separators, query strings, fragments, or other hosts.
    $expectedUrl = "https://github.com/MaxMiksa/flashpeek/releases/download/v$releaseVersion/FlashPeek-Setup.exe"
    $url = $release.installerUrl
    if ($url -ceq "https://github.com/MaxMiksa/flashpeek/releases/download/v$releaseVersion/FlashPeek.zip") {
        throw "FlashPeek $releaseVersion is portable. Download $url, extract the entire ZIP into a new folder, then run FlashPeek.exe. This script only supports legacy Setup releases."
    }
    if ($url -notmatch '\Ahttps://github\.com/[-A-Za-z0-9._~/%]+\z' -or
        $url -match '%(?![A-Fa-f0-9]{2})|%2f|%5c' -or
        -not [string]::Equals([Uri]::UnescapeDataString($url), $expectedUrl, [StringComparison]::OrdinalIgnoreCase)) {
        throw 'FlashPeek release metadata has an invalid installerUrl. Expected the official GitHub release asset.'
    }
    return $release
}

function Get-FlashPeekInstallerArguments {
    param([string]$InstallDir, [switch]$NoPath, [switch]$NoHotkey)

    $tasks = @()
    if (-not $NoPath) { $tasks += 'addtopath' }
    if (-not $NoHotkey) { $tasks += 'hotkey' }
    $installerArgs = @('/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/SP-',
        ('/TASKS="{0}"' -f ($tasks -join ',')))
    if ($InstallDir) {
        if ($InstallDir -match '["\x00-\x1F]') { throw 'InstallDir contains invalid path characters.' }
        if (-not $NoPath -and $InstallDir -match '[;%]') {
            throw 'To add FlashPeek to PATH, choose a folder without semicolons or percent signs, or use -NoPath.'
        }
        $installerArgs += ('/DIR="{0}"' -f $InstallDir)
    }
    return $installerArgs
}

function Save-FlashPeekDownload {
    param([string]$Url, [string]$Destination)

    $ProgressPreference = 'SilentlyContinue'
    $webArgs = @{ Uri = $Url; OutFile = $Destination; UseBasicParsing = $true; ErrorAction = 'Stop' }
    $isWindowsPowerShell = $PSVersionTable.PSVersion.Major -eq 5
    if ($isWindowsPowerShell) {
        $previousProtocol = [Net.ServicePointManager]::SecurityProtocol
        [Net.ServicePointManager]::SecurityProtocol = [Net.SecurityProtocolType]::Tls12
    } else {
        $webArgs.SslProtocol = 'Tls12'
    }
    try {
        for ($attempt = 1; $attempt -le 3; $attempt++) {
            try {
                Invoke-WebRequest @webArgs
                return
            } catch {
                if ($attempt -eq 3) { throw "Download failed after 3 attempts ($Url): $($_.Exception.Message)" }
                Start-Sleep -Seconds $attempt
            }
        }
    } finally {
        if ($isWindowsPowerShell) { [Net.ServicePointManager]::SecurityProtocol = $previousProtocol }
    }
}

function Start-FlashPeekSetup {
    param([string]$File, [string[]]$Arguments)

    # Wait for Setup itself, not its process tree: the tray app stays running.
    $process = Start-Process -FilePath $File -ArgumentList ($Arguments -join ' ') -PassThru -ErrorAction Stop
    try {
        $process.WaitForExit()
        return $process.ExitCode
    } finally {
        $process.Dispose()
    }
}

function Get-FlashPeekInstalledDirectory {
    $location = Get-ItemPropertyValue -LiteralPath 'HKCU:\Software\Microsoft\Windows\CurrentVersion\Uninstall\dev.flashpeek.windows_is1' -Name 'InstallLocation' -ErrorAction SilentlyContinue
    if ($location) { return $location }
    $location = Get-ItemPropertyValue -LiteralPath 'HKCU:\Software\dev.flashpeek.windows' -Name 'AddedToPath' -ErrorAction SilentlyContinue
    if ($location) { return $location }
    return Join-Path $env:LOCALAPPDATA 'Programs\FlashPeek'
}

function Add-FlashPeekSessionPath {
    param([string]$Directory)

    $target = $Directory.TrimEnd('\')
    foreach ($entry in ($env:Path -split ';')) {
        if ([string]::Equals($entry.Trim().Trim('"').TrimEnd('\'), $target, [StringComparison]::OrdinalIgnoreCase)) {
            return
        }
    }
    if ($env:Path) { $env:Path = $env:Path.TrimEnd(';') + ';' + $Directory }
    else { $env:Path = $Directory }
}

function Invoke-FlashPeekInstall {
    param(
        [string]$Version,
        [string]$InstallDir,
        [switch]$NoPath,
        [switch]$NoHotkey,
        [scriptblock]$Downloader = { Save-FlashPeekDownload @args },
        [scriptblock]$InstallerRunner = { Start-FlashPeekSetup @args }
    )
    $ErrorActionPreference = 'Stop'

    $metadataUrl = Get-FlashPeekMetadataUrl -Version $Version
    if ($InstallDir) {
        $provider = $null
        $drive = $null
        $InstallDir = $ExecutionContext.SessionState.Path.GetUnresolvedProviderPathFromPSPath(
            $InstallDir, [ref]$provider, [ref]$drive
        )
        if ($provider.Name -ne 'FileSystem') { throw 'InstallDir must be a Windows file system path.' }
        $InstallDir = [IO.Path]::GetFullPath($InstallDir)
    }
    $installerArgs = Get-FlashPeekInstallerArguments -InstallDir $InstallDir -NoPath:$NoPath -NoHotkey:$NoHotkey

    $tempDir = Join-Path ([IO.Path]::GetTempPath()) ('flashpeek-install-' + [Guid]::NewGuid().ToString('N'))
    $null = [IO.Directory]::CreateDirectory($tempDir)
    try {
        $metadataFile = Join-Path $tempDir 'flashpeek-update.json'
        $setupFile = Join-Path $tempDir 'FlashPeek-Setup.exe'
        $null = & $Downloader $metadataUrl $metadataFile
        $release = ConvertTo-FlashPeekRelease -Json ([IO.File]::ReadAllText($metadataFile)) -Version $Version
        $null = & $Downloader $release.installerUrl $setupFile
        if ((Get-FileHash -LiteralPath $setupFile -Algorithm SHA256).Hash -ine $release.sha256) {
            throw 'FlashPeek installer SHA256 mismatch. The installer was not run.'
        }
        $exitCode = & $InstallerRunner $setupFile $installerArgs
        if ($exitCode -ne 0) { throw "FlashPeek Setup failed (exit code $exitCode)." }
    } finally {
        Remove-Item -LiteralPath $tempDir -Recurse -Force -ErrorAction SilentlyContinue
    }

    if (-not $InstallDir) { $InstallDir = Get-FlashPeekInstalledDirectory }
    if (-not $NoPath) { Add-FlashPeekSessionPath $InstallDir }

    Write-Host "FlashPeek $($release.version) installed to $InstallDir"
    if ($NoPath) {
        Write-Host ('Preview a file: & "{0}" <path> (PATH option disabled)' -f (Join-Path $InstallDir 'FlashPeek.exe'))
    } else {
        Write-Host 'Preview a file: flashpeek <path>'
    }
    if ($NoHotkey) {
        Write-Host ('Space preview is off. To start it manually, run "{0}".' -f (Join-Path $InstallDir 'FlashPeekHotkey.exe'))
    } else {
        Write-Host 'Space preview is enabled and running in the system tray.'
    }
}

function Assert-FlashPeekPlatform {
    $architecture = $env:PROCESSOR_ARCHITEW6432
    if (-not $architecture) { $architecture = $env:PROCESSOR_ARCHITECTURE }
    if ([Environment]::OSVersion.Platform -ne [PlatformID]::Win32NT -or
        -not [Environment]::Is64BitOperatingSystem -or
        ($architecture -ne 'AMD64' -and
            ($architecture -ne 'ARM64' -or [Environment]::OSVersion.Version.Build -lt 22000))) {
        throw 'FlashPeek requires 64-bit Windows (x64, or Windows 11 on ARM64 with x64 emulation).'
    }
}

if (-not $NoRun) {
    Assert-FlashPeekPlatform
    if (-not $PSBoundParameters.ContainsKey('Version')) { $Version = $env:FLASHPEEK_VERSION }
    if (-not $PSBoundParameters.ContainsKey('InstallDir')) { $InstallDir = $env:FLASHPEEK_INSTALL_DIR }
    if (-not $PSBoundParameters.ContainsKey('NoPath')) { $NoPath = $env:FLASHPEEK_NO_PATH -in '1', 'true', 'yes' }
    if (-not $PSBoundParameters.ContainsKey('NoHotkey')) { $NoHotkey = $env:FLASHPEEK_NO_HOTKEY -in '1', 'true', 'yes' }
    Invoke-FlashPeekInstall -Version $Version -InstallDir $InstallDir -NoPath:$NoPath -NoHotkey:$NoHotkey
}
