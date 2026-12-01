param([Parameter(Mandatory)][string]$NshExe,[Parameter(Mandatory)][string]$Output,
    [ValidateRange(2,40)][int]$Trials=20)
$ErrorActionPreference = 'Stop'
$refs = Get-Content -Raw -LiteralPath (Join-Path $Output 'refs.json') | ConvertFrom-Json -AsHashtable
if ($refs.baseline -cnotmatch '^[0-9a-f]{40}$' -or $refs.candidate -cnotmatch '^[0-9a-f]{40}$' -or
    $refs.baseline -eq $refs.candidate) { throw 'Expected distinct resolved baseline and candidate SHAs.' }
$probe = Join-Path $PSScriptRoot 'probe_hosted_desktop.py'
& python $probe --root $Output
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
if (-not ((Get-Content -Raw (Join-Path $Output 'preflight.json') | ConvertFrom-Json).preflight)) {
    throw 'This runner has no usable interactive desktop; no desktop benchmark was measured.'
}
$packages = @{}
$portable = @{}
foreach ($side in 'baseline','candidate') {
    $src = Join-Path $env:RUNNER_TEMP "desktop-$side-src"
    git worktree add --quiet --detach $src $refs[$side]
    if ($LASTEXITCODE -ne 0) { throw "Checkout failed: $side" }
    $dist = Join-Path $env:RUNNER_TEMP "desktop-$side-dist"
    & (Join-Path $src 'scripts/Build-Preview.ps1') -NshExe $NshExe -OutputDir $dist
    $portable[$side] = Join-Path $dist 'FlashPeek'
    if (!(Test-Path -LiteralPath (Join-Path $portable[$side] 'FlashPeekHotkey.exe'))) {
        throw "Desktop benchmarking requires a FlashPeek-branded portable build: $side. Older tags may use the backend suite."
    }
    $ws = (New-Item -ItemType Directory -Path (Join-Path $env:RUNNER_TEMP "desktop-$side-test")).FullName
    & (Join-Path $PSScriptRoot 'Prepare-Isolated.ps1') -PackageDir $portable[$side] -Workspace $ws -SourceDir $src -EnableBenchmarkSpace
    $packages[$side] = Join-Path $ws 'isolated/FlashPeek'
}
& python $probe --root (Join-Path $Output 'release-guard') --package $portable.candidate --release-guard
if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
$first = 2 * [int][Math]::Floor($Trials / 2)
$last = 2 * $Trials - $first
foreach ($item in @(@{Side='baseline';Block=1;Count=$first}, @{Side='candidate';Block=1;Count=$first},
                    @{Side='candidate';Block=2;Count=$last}, @{Side='baseline';Block=2;Count=$last})) {
    $dir = Join-Path $Output "$($item.Side)-$($item.Block)"
    & python $probe --root $dir --package $packages[$item.Side] --trials $item.Count
    if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
}
& python (Join-Path $PSScriptRoot 'compare_hosted_desktop.py') $Output $refs.baseline $refs.candidate $Trials
exit $LASTEXITCODE
