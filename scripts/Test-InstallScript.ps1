# Offline contract tests. Run with either powershell.exe or pwsh -NoProfile -File.
$ErrorActionPreference = 'Stop'
$installerPath = Join-Path (Split-Path -Parent $PSScriptRoot) 'install.ps1'

function Assert-That([bool]$Condition, [string]$Message) {
    if (-not $Condition) { throw "Assertion failed: $Message" }
}

function Assert-Rejected([scriptblock]$Action, [string]$Case, [string]$ErrorPattern) {
    try { $null = & $Action } catch {
        if ($ErrorPattern -and $_.Exception.Message -notmatch $ErrorPattern) { throw }
        return
    }
    throw "Expected rejection: $Case"
}

# Tripwires in addition to dependency injection. The fixture "exe" is plain text.
function Invoke-WebRequest { throw 'Unexpected network access in offline test' }
function Start-Process { throw 'Unexpected process launch in offline test' }
function Get-ItemPropertyValue { throw 'Unexpected registry access in offline test' }

# Running the suite under both engines checks both parsers.
$sourceBytes = [IO.File]::ReadAllBytes($installerPath)
foreach ($byte in $sourceBytes) {
    if ($byte -gt 0x7F) { throw 'install.ps1 must contain only ASCII bytes.' }
}
$source = [Text.Encoding]::ASCII.GetString($sourceBytes)
$null = [scriptblock]::Create($source)
. $installerPath -NoRun

$releaseBase = 'https://github.com/MaxMiksa/flashpeek/releases'
$tagBase = "$releaseBase/download/v0.2.6"
$metadataName = 'flashpeek-update.json'
$setupName = 'FlashPeek-Setup.exe'
Assert-That ((Get-FlashPeekMetadataUrl) -ceq "$releaseBase/latest/download/$metadataName") 'latest metadata URL'
foreach ($pin in '0.2.6', 'v0.2.6') {
    Assert-That ((Get-FlashPeekMetadataUrl -Version $pin) -ceq "$tagBase/$metadataName") "metadata URL for $pin"
}
foreach ($badPin in '../0.2.6', 'v0.2.6?next=bad', 'not-a-version') {
    Assert-Rejected { Get-FlashPeekMetadataUrl -Version $badPin } "invalid pin $badPin"
}

function Assert-SetupArguments($Actual, [string]$Target, [bool]$WantPath, [bool]$WantHotkey) {
    Assert-That ($Actual -is [array]) 'setup arguments must be separate strings'
    foreach ($item in $Actual) { Assert-That ($item -is [string]) 'non-string setup argument' }
    foreach ($flag in '/VERYSILENT', '/SUPPRESSMSGBOXES', '/NORESTART', '/SP-') {
        Assert-That ($Actual -contains $flag) "missing $flag"
    }
    Assert-That ($Actual -contains ('/DIR="{0}"' -f $Target)) 'quoted directory containing spaces'
    $tasks = @(if ($WantPath) { 'addtopath' }; if ($WantHotkey) { 'hotkey' })
    $taskArgs = @($Actual | Where-Object { $_ -like '/TASKS=*' })
    Assert-That ($taskArgs.Count -eq 1 -and $taskArgs[0] -ceq ('/TASKS="{0}"' -f ($tasks -join ','))) 'explicit Inno tasks'
}

$originalPath = $env:Path
$originalTemp = $env:TEMP
$originalTmp = $env:TMP
$fixtureParent = [IO.Path]::GetFullPath([IO.Path]::GetTempPath())
$fixtureLeaf = 'flashpeek-test-' + [guid]::NewGuid().ToString('N')
$fixtureRoot = Join-Path $fixtureParent $fixtureLeaf
$null = New-Item -ItemType Directory -Path $fixtureRoot
try {
    $scratch = Join-Path $fixtureRoot 'downloads'
    $fixtureTarget = Join-Path $fixtureRoot 'Install With Spaces'
    $null = New-Item -ItemType Directory -Path $scratch, $fixtureTarget
    $env:TEMP = $env:TMP = $scratch
    $fixturePayload = Join-Path $fixtureRoot 'inert.txt'
    [IO.File]::WriteAllText($fixturePayload, 'not an executable')
    $fixtureRelease = @{
        version = '0.2.6'
        installerUrl = "$tagBase/$setupName"
        sha256 = (Get-FileHash -LiteralPath $fixturePayload -Algorithm SHA256).Hash.ToLowerInvariant()
        notes = "$releaseBase/tag/v0.2.6"
    }
    $fixtureJson = $fixtureRelease | ConvertTo-Json -Compress
    $parsed = ConvertTo-FlashPeekRelease -Json $fixtureJson -Version '0.2.6'
    foreach ($key in 'version', 'installerUrl', 'sha256') {
        Assert-That ($parsed.$key -eq $fixtureRelease[$key]) "parsed release $key"
        $missing = $fixtureRelease.Clone()
        $missing.Remove($key)
        Assert-Rejected { ConvertTo-FlashPeekRelease -Json ($missing | ConvertTo-Json) } "missing $key" $key
    }
    $encoded = $fixtureRelease.Clone()
    $encoded.installerUrl = "$tagBase/FlashPeek%2DSetup.exe"
    $null = ConvertTo-FlashPeekRelease -Json ($encoded | ConvertTo-Json)
    Assert-Rejected { ConvertTo-FlashPeekRelease -Json '{' } 'malformed metadata'
    Assert-Rejected { ConvertTo-FlashPeekRelease -Json $fixtureJson -Version '0.2.7' } 'mismatched pin'
    foreach ($badField in @(
        @{version = '../0.2.6'}, @{sha256 = 'abc'}, @{sha256 = ('z' * 64)},
        @{installerUrl = "http://github.com/MaxMiksa/flashpeek/releases/download/v0.2.6/$setupName"},
        @{installerUrl = "https://example.org/download/v0.2.6/$setupName"},
        @{installerUrl = "https://github.com/other/flashpeek/releases/download/v0.2.6/$setupName"},
        @{installerUrl = "$releaseBase/download/v0.2.7/$setupName"},
        @{installerUrl = "$tagBase/other.exe"},
        @{installerUrl = "$tagBase%2F$setupName"},
        @{installerUrl = "$tagBase/$setupName#fragment"}
    )) {
        $invalid = $fixtureRelease.Clone()
        foreach ($key in $badField.Keys) { $invalid[$key] = $badField[$key] }
        Assert-Rejected { ConvertTo-FlashPeekRelease -Json ($invalid | ConvertTo-Json) } "invalid metadata: $($badField.Values)"
    }

    foreach ($skipPath in $false, $true) {
        foreach ($skipHotkey in $false, $true) {
            $flags = Get-FlashPeekInstallerArguments -InstallDir $fixtureTarget -NoPath:$skipPath -NoHotkey:$skipHotkey
            Assert-SetupArguments $flags $fixtureTarget (!$skipPath) (!$skipHotkey)
        }
    }
    foreach ($invalidTarget in "$fixtureTarget;extra", "$fixtureTarget%extra") {
        Assert-Rejected { Get-FlashPeekInstallerArguments -InstallDir $invalidTarget } 'reserved PATH character' 'semicolons or percent'
        $flags = Get-FlashPeekInstallerArguments -InstallDir $invalidTarget -NoPath
        Assert-SetupArguments $flags $invalidTarget $false $true
    }

    $fixtureDownloader = {
        param($url, $destination)
        $dest = [IO.Path]::GetFullPath($destination)
        Assert-That ($dest.StartsWith("$scratch\", [StringComparison]::OrdinalIgnoreCase)) 'download outside private TEMP'
        $trial.Downloads += [string]$url
        if ($url -ceq $trial.MetadataUrl) {
            [IO.File]::WriteAllText($dest, $fixtureJson)
        } elseif ($url -ceq $fixtureRelease.installerUrl) {
            $trial.Payload = $dest
            Copy-Item -LiteralPath $fixturePayload -Destination $dest
            if ($trial.Corrupt) { [IO.File]::AppendAllText($dest, 'changed in transit') }
        } else { throw "Unexpected fixture URL: $url" }
    }
    $fixtureRunner = {
        param($file, $arguments)
        $trial.Runs++
        $trial.File = $file
        $trial.Flags = $arguments
        $trial.Extra = $args.Count
        $trial.SawPayload = [IO.File]::Exists($file) -and
            ([IO.File]::ReadAllText($file) -ceq [IO.File]::ReadAllText($fixturePayload))
        return $trial.ExitCode
    }

    foreach ($case in 'latest', 'pinned', 'no path', 'bad hash', 'runner failed') {
        $omitPath = $case -eq 'no path'
        $trial = @{
            MetadataUrl = "$tagBase/$metadataName"; Downloads = @(); Runs = 0
            Corrupt = $case -eq 'bad hash'; ExitCode = 0
        }
        $options = @{
            InstallDir = $fixtureTarget; Downloader = $fixtureDownloader; InstallerRunner = $fixtureRunner
            NoPath = $omitPath; NoHotkey = $omitPath
        }
        if ($case -eq 'latest') { $trial.MetadataUrl = "$releaseBase/latest/download/$metadataName" }
        else { $options.Version = 'v0.2.6' }
        if ($case -eq 'runner failed') { $trial.ExitCode = 17 }
        # Check that an existing differently cased, backslash-terminated entry is not duplicated.
        if ($case -eq 'pinned') { $env:Path = $originalPath.TrimEnd(';') + ';' + $fixtureTarget.ToUpperInvariant() + '\' }
        else { $env:Path = $originalPath }
        $beforeInstall = $env:Path
        $expectFailure = $trial.Corrupt -or $trial.ExitCode -ne 0
        if ($trial.Corrupt) { Assert-Rejected { Invoke-FlashPeekInstall @options } $case 'SHA256 mismatch' }
        elseif ($expectFailure) { Assert-Rejected { Invoke-FlashPeekInstall @options } $case 'exit code 17' }
        else { $null = Invoke-FlashPeekInstall @options }

        Assert-That (($trial.Downloads -join '|') -ceq "$($trial.MetadataUrl)|$($fixtureRelease.installerUrl)") "download sequence: $case"
        if ($trial.Corrupt) { Assert-That ($trial.Runs -eq 0) 'hash mismatch must stop before runner' }
        else {
            Assert-That ($trial.Runs -eq 1 -and $trial.SawPayload -and $trial.File -eq $trial.Payload) "runner payload: $case"
            Assert-That ($trial.Extra -eq 0) 'pass the setup arguments as a single array'
            Assert-SetupArguments $trial.Flags $fixtureTarget (!$omitPath) (!$omitPath)
        }
        Assert-That (@(Get-ChildItem -Force -LiteralPath $scratch).Count -eq 0) "temporary downloads left after $case"
        if ($expectFailure -or $omitPath -or $case -eq 'pinned') {
            Assert-That ($env:Path -ceq $beforeInstall) "PATH changed after $case"
        }
        else {
            $entries = @($env:Path -split ';' | Where-Object { $_.Trim('"').TrimEnd('\') -eq $fixtureTarget })
            Assert-That ($entries.Count -eq 1) "expected one install directory on process PATH after $case"
        }
    }

    # Exercise the public entry points, with the underlying network and process commands still mocked.
    & {
        function Invoke-WebRequest {
            param($Uri, $OutFile, [switch]$UseBasicParsing, $SslProtocol, $ErrorAction)
            Assert-That ($UseBasicParsing -and $ProgressPreference -eq 'SilentlyContinue') 'download options'
            if ($PSVersionTable.PSVersion.Major -eq 5) {
                Assert-That ([Net.ServicePointManager]::SecurityProtocol -eq [Net.SecurityProtocolType]::Tls12) 'desktop TLS 1.2'
            } else {
                Assert-That ($SslProtocol -eq 'Tls12') 'core TLS 1.2'
            }
            $trial.Attempts++
            if ($trial.Attempts -le $trial.Failures) { throw 'Mock transient network failure' }
            & $fixtureDownloader $Uri $OutFile
        }
        function Start-Sleep {}
        function Start-Process {
            param($FilePath, $ArgumentList, [switch]$PassThru, $ErrorAction)
            Assert-That ($PassThru) 'expected a setup process handle'
            $trial.ArgumentList = $ArgumentList
            $null = & $fixtureRunner $FilePath @()
            $fakeProcess = [pscustomobject]@{ ExitCode = 0 }
            Add-Member -InputObject $fakeProcess -MemberType ScriptMethod -Name WaitForExit -Value {}
            Add-Member -InputObject $fakeProcess -MemberType ScriptMethod -Name Dispose -Value {}
            return $fakeProcess
        }

        $previousOverrides = @{}
        foreach ($name in 'FLASHPEEK_VERSION', 'FLASHPEEK_INSTALL_DIR', 'FLASHPEEK_NO_PATH', 'FLASHPEEK_NO_HOTKEY') {
            $previousOverrides[$name] = [Environment]::GetEnvironmentVariable($name, 'Process')
        }
        try {
            $trial = @{ MetadataUrl = "$tagBase/$metadataName"; Downloads = @(); Runs = 0; ExitCode = 0; Attempts = 0; Failures = 2 }
            $env:FLASHPEEK_VERSION = 'v0.2.6'
            $env:FLASHPEEK_INSTALL_DIR = $fixtureTarget
            $env:FLASHPEEK_NO_PATH = 'YeS'
            $env:FLASHPEEK_NO_HOTKEY = 'TrUe'
            $source | Invoke-Expression
            Assert-That ($trial.Runs -eq 1 -and $trial.SawPayload -and $trial.Attempts -eq 4) 'IEX entry and download retries'
            Assert-That ($trial.ArgumentList.Contains('/TASKS=""') -and $env:Path -ceq $originalPath) 'IEX environment switches'
            Assert-That ($trial.ArgumentList.Contains(('/DIR="{0}"' -f $fixtureTarget))) 'IEX install directory'

            $trial = @{ MetadataUrl = "$releaseBase/latest/download/$metadataName"; Downloads = @(); Runs = 0; ExitCode = 0; Attempts = 0; Failures = 0 }
            $env:FLASHPEEK_INSTALL_DIR = "$fixtureTarget-ignored"
            & $installerPath -Version '' -InstallDir $fixtureTarget -NoPath:$false -NoHotkey:$false
            Assert-That ($trial.Runs -eq 1 -and $trial.SawPayload) 'explicit empty version selects latest'
            Assert-That ($trial.ArgumentList.Contains('/TASKS="addtopath,hotkey"')) 'explicit false switches override environment'
            Assert-That ($trial.ArgumentList.Contains(('/DIR="{0}"' -f $fixtureTarget))) 'explicit install directory overrides environment'
            Assert-That ($env:Path.EndsWith(";$fixtureTarget", [StringComparison]::Ordinal)) 'public entry updates session PATH'

            $trial = @{ Attempts = 0; Failures = 4 }
            Assert-Rejected { Save-FlashPeekDownload $releaseBase (Join-Path $scratch 'ignored') } 'retry limit' 'after 3 attempts'
            Assert-That ($trial.Attempts -eq 3) 'stop retrying after three attempts'
        } finally {
            foreach ($name in $previousOverrides.Keys) {
                [Environment]::SetEnvironmentVariable($name, $previousOverrides[$name], 'Process')
            }
        }
    }
} finally {
    $env:Path = $originalPath
    $env:TEMP = $originalTemp
    $env:TMP = $originalTmp
    $cleanupRoot = (Resolve-Path -LiteralPath $fixtureRoot -ErrorAction Stop).ProviderPath
    if ([IO.Path]::GetDirectoryName($cleanupRoot) -ne $fixtureParent.TrimEnd('\') -or
        [IO.Path]::GetFileName($cleanupRoot) -ne $fixtureLeaf) { throw "Unexpected fixture path: $cleanupRoot" }
    Remove-Item -LiteralPath $cleanupRoot -Recurse -Force
}
Write-Host 'Offline installer tests passed.'
