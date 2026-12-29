# Optional, pinned static x64 decoder build. Keep dependencies outside the source tree.
$ErrorActionPreference = 'Stop'
$repo = Join-Path $PSScriptRoot '..\dist\vcpkg'
if (!(Test-Path -LiteralPath $repo)) {
    git clone --depth 1 --branch 2026.10.16 https://github.com/microsoft/vcpkg.git $repo
    if ($LASTEXITCODE) { throw 'vcpkg clone failed' }
}
if ((git -C $repo rev-parse HEAD) -ne '9eec002df1cd109f8f104cd966a763daf9751489') {
    throw 'Unexpected vcpkg revision; use a clean dist\vcpkg directory.'
}
& (Join-Path $repo 'bootstrap-vcpkg.bat') -disableMetrics
if ($LASTEXITCODE) { throw 'vcpkg bootstrap failed' }
$ports = @('libarchive[core,bzip2,lzma]', 'zlib', 'libdeflate', 'lunasvg') |
    ForEach-Object { $_ + ':x64-windows-static' }
& (Join-Path $repo 'vcpkg.exe') install @ports --disable-metrics --classic
if ($LASTEXITCODE) { throw 'Static preview codec install failed' }
