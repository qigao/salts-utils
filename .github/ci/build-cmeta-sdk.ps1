$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

if ($env:CMETA_REF -cnotmatch '^[0-9a-f]{40}$') { throw 'CMETA_REF must select an immutable commit' }
$root = (Resolve-Path -LiteralPath 'build/upstream/cmeta').Path
$actual = git -C $root rev-parse HEAD
if ($actual -cne $env:CMETA_REF) { throw "CMeta source is $actual, expected $env:CMETA_REF" }

# Inherit the upstream matrix's compiler and sanitizer settings for the CI SDK.
$manifestPath = Join-Path $root 'slate.json'
$manifest = Get-Content -LiteralPath $manifestPath -Raw | ConvertFrom-Json -AsHashtable
if ($manifest.version -cne $env:CMETA_VERSION) {
  throw "CMeta source version is $($manifest.version), expected $env:CMETA_VERSION"
}
$manifest.presets['salts-utils-sdk'] = @{ inherits = $env:CI_PRESET; tests = $false }
$manifest | ConvertTo-Json -Depth 32 | Set-Content -LiteralPath $manifestPath -Encoding utf8

$output = [IO.Path]::GetFullPath("build/$env:SDK_PROFILE/cmeta")
$versions = "$env:SALTS_BASE_VERSION-$env:CMETA_VERSION"
$prefix = "$output/sdk-$versions"
# Base and CMeta package manifests must resolve shared runtime files to one path.
slate fs copy-dir $env:SALTS_BASE_ROOT $prefix

slate install --root $root --preset salts-utils-sdk --platform $env:SLATE_PLATFORM `
  --compiler $env:SLATE_COMPILER --build-dir "$output/slate-$versions" --components runtime,dev --prefix $prefix

$package = Get-Content -LiteralPath "$prefix/share/slate/cmeta_cmeta/pkg.json" -Raw | ConvertFrom-Json
if ($package.version -cne $env:CMETA_VERSION) {
  throw "Installed CMeta package version differs from CMETA_VERSION=$env:CMETA_VERSION"
}
$sdk = $prefix.Replace('\', '/')
"SALTS_BASE_ROOT=$sdk" >> $env:GITHUB_ENV
"CMETA_ROOT=$sdk" >> $env:GITHUB_ENV
