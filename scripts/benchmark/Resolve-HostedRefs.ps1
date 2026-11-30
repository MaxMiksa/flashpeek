param([Parameter(Mandatory)][string]$Baseline,[Parameter(Mandatory)][string]$Candidate)
$ErrorActionPreference = 'Stop'
function Get-Commit([string]$ref) {
    if ($ref -notmatch '^[A-Za-z0-9][A-Za-z0-9._/-]{0,127}$') { throw 'Use a tag, branch or commit SHA.' }
    foreach ($name in @("refs/tags/$ref", "refs/remotes/origin/$ref", $ref)) {
        $sha = git rev-parse --verify --quiet --end-of-options "$name^{commit}"
        if ($LASTEXITCODE -eq 0 -and $sha -cmatch '^[0-9a-f]{40}$') { return $sha }
    }
    throw "Could not resolve requested version: $ref"
}
$a = Get-Commit $Baseline
$b = Get-Commit $Candidate
if ($a -eq $b) { throw 'Baseline and candidate must differ.' }
return @{baseline=$a;candidate=$b}
