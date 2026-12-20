$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

if ($env:SLATE_COMPILER -eq 'msvc') {
  $env:VCPKG_INSTALLED_DIR_MSVC = $env:VCPKG_INSTALLED_DIR
}

$output = "build/$env:CI_PRESET"
$stage = "$output/stage"
$selectors = @('--preset', $env:CI_PRESET, '--platform', $env:SLATE_PLATFORM, '--compiler', $env:SLATE_COMPILER,
               '--build-dir', "$output/slate")
slate doctor @selectors
slate build @selectors
if ($env:RUN_NATIVE_TESTS -eq 'true') {
  slate test @selectors | Tee-Object -FilePath "$output/slate-tests.log"
}
slate install @selectors --components runtime,dev --prefix $stage

if ($env:SLATE_PLATFORM.StartsWith('android-')) {
  $readelf = Join-Path $env:ANDROID_NDK_TOOLCHAIN_DIR 'bin/llvm-readelf'
  $libraries = @(Get-ChildItem -LiteralPath $stage -Filter *.so -File -Recurse)
  if (!$libraries.Count) { throw 'Android SDK has no shared libraries' }
  foreach ($library in $libraries) {
    $headers = & $readelf --program-headers --wide $library.FullName
    $loads = $headers | Select-String '^\s*LOAD\s+.+\s0x([0-9a-fA-F]+)\s*$'
    if (!$loads) { throw "No ELF LOAD segments in $library" }
    foreach ($load in $loads) {
      if ([Convert]::ToInt32($load.Matches[0].Groups[1].Value, 16) -lt 16384) {
        throw "$library has an ELF LOAD segment with less than 16 KiB alignment"
      }
    }
  }
}

$package = Get-Content -LiteralPath "$stage/share/slate/data_bind/pkg.json" -Raw | ConvertFrom-Json
$version = (Get-Content -LiteralPath vcpkg.json -Raw | ConvertFrom-Json).'version-semver'
if ($package.version -cne $version) { throw 'Slate SDK version differs from vcpkg.json' }

@{
  schema = 1
  source = $env:GITHUB_SHA
  cache_source = $env:VCPKG_CACHE_SOURCE
  profile = $env:SDK_PROFILE
  preset = $env:CI_PRESET
  base_version = $env:SALTS_BASE_VERSION
  base = (Get-Content -LiteralPath "$env:SALTS_BASE_ROOT/sdk-restore-receipt.json" -Raw | ConvertFrom-Json)
  cmeta_ref = $env:CMETA_REF
  cmeta_version = $env:CMETA_VERSION
  cmeta = (Get-Content -LiteralPath "$env:CMETA_ROOT/sdk-restore-receipt.json" -Raw | ConvertFrom-Json)
  native_tests = $env:RUN_NATIVE_TESTS
} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath "$stage/salts-utils-sdk-manifest.json" -Encoding utf8

$entries = @(Get-ChildItem -LiteralPath $stage -Force -Name | Sort-Object)
slate fs pack -C $stage "$output/salts-utils-sdk.tar" @entries
