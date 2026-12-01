param([string]$Preset)
$ErrorActionPreference = 'Stop'
if ($env:CMETA_REF -cnotmatch '^[0-9a-f]{40}$') { throw 'CMETA_REF must select an immutable commit' }
$root = [IO.Path]::GetFullPath('build/upstream/cmeta')
$actual = git -C $root rev-parse HEAD
if ($LASTEXITCODE -ne 0 -or $actual -cne $env:CMETA_REF) { throw 'Unexpected CMeta SDK source' }
$prefix = "$root/build/$Preset/stage"
Push-Location $root
try {
  if ($IsWindows) {
    & ./cmake/WithVs.cmd cmake --preset $Preset -DBUILD_TESTS=OFF "-DCMAKE_INSTALL_PREFIX=$prefix"
  } else {
    cmake --preset $Preset -DBUILD_TESTS=OFF "-DCMAKE_INSTALL_PREFIX=$prefix"
  }
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
  if ($IsWindows) { & ./cmake/WithVs.cmd cmake --build --preset $Preset }
  else { cmake --build --preset $Preset }
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
  cmake --install "build/$Preset"
  if ($LASTEXITCODE -ne 0) { exit $LASTEXITCODE }
} finally { Pop-Location }
$version = Select-String -LiteralPath "$prefix/lib/cmake/CMeta/CMetaConfigVersion.cmake" `
  -Pattern '^set\(PACKAGE_VERSION "([^"]+)"\)$'
if ($version.Matches.Groups[1].Value -cne $env:CMETA_VERSION) {
  throw "Installed CMeta package version differs from CMETA_VERSION=$env:CMETA_VERSION"
}
"CMETA_ROOT=$($prefix.Replace('\', '/'))" >> $env:GITHUB_ENV
