param([string]$Baseline,[Parameter(Mandatory)][string]$Candidate,[Parameter(Mandatory)][string]$Report)
$ErrorActionPreference = 'Stop'
function Get-Commit([string]$ref) {
    if ($ref -notmatch '^[A-Za-z0-9][A-Za-z0-9._/-]{0,127}$') { throw 'Use a tag, branch or commit SHA.' }
    $names = if ($ref -match '^[0-9a-f]{40}$') { @($ref) } else { @("refs/tags/$ref", "refs/remotes/origin/$ref", $ref) }
    foreach ($name in $names) {
        $sha = git rev-parse --verify --quiet --end-of-options "$name^{commit}"
        if ($LASTEXITCODE -eq 0 -and $sha -cmatch '^[0-9a-f]{40}$') { return $sha }
    }
    throw "Could not resolve requested version: $ref"
}
$refs = @{candidate=(Get-Commit $Candidate)}
if ($Baseline) {
    $refs.baseline = Get-Commit $Baseline
    if ($refs.baseline -eq $refs.candidate) { throw 'Baseline and candidate must differ.' }
}
New-Item -ItemType Directory -Path $Report -ErrorAction Stop | Out-Null
$refs | ConvertTo-Json | Set-Content -LiteralPath (Join-Path $Report 'refs.json') -Encoding utf8
return $refs
