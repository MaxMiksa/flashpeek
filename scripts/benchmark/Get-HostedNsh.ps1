$ErrorActionPreference = 'Stop'
$archive = Join-Path $env:RUNNER_TEMP 'nsh-windows-x86_64.zip'
$uri = 'https://github.com/longbridge/nsh/releases/download/v0.7.2/nsh-windows-x86_64.zip'
Invoke-WebRequest -Uri $uri -OutFile $archive -MaximumRetryCount 3 -TimeoutSec 180
if ((Get-FileHash -Algorithm SHA256 -LiteralPath $archive).Hash -ine 'f22684757c75e744a3ede334ee0f3c395970f81e975349f33295d61734b7d640') {
    throw 'NSH Windows SDK checksum mismatch.'
}
$root = Join-Path $env:RUNNER_TEMP 'nsh-sdk'
Expand-Archive -LiteralPath $archive -DestinationPath $root
$binary = @(Get-ChildItem $root -Recurse -File -Filter 'nsh.exe' | Where-Object { $_.Directory.Name -eq 'bin' })
if ($binary.Count -ne 1) { throw 'Expected exactly one NSH SDK bin/nsh.exe.' }
"NSH_EXE=$($binary[0].FullName)" >> $env:GITHUB_ENV
