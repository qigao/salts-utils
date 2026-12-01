$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true

switch -Regex ($env:SDK_PROFILE) {
  '^(windows|linux|macos)-(msvc|llvm-mingw|gcc|clang)-(x64|arm64)(-tsan)?$' {
    $platform = "$($Matches[1])-$($Matches[3])"
    $compiler = $Matches[2]
    $preset = switch ($compiler) {
      'msvc' { 'tests-msvc' }
      'clang' { if ($Matches[4]) { 'tsan' } else { 'tests' } }
      default { 'tests' }
    }
  }
  '^android-(arm64|x64)$' {
    $platform = $env:SDK_PROFILE
    $compiler = 'clang'
    $preset = 'release'
  }
  default { throw "Unsupported SaltsUtils SDK profile: $env:SDK_PROFILE" }
}

if ($compiler -eq 'msvc') {
  $env:VCPKG_INSTALLED_DIR_MSVC = $env:VCPKG_INSTALLED_DIR
  $env:SALTS_BASE_ROOT_MSVC = $env:SALTS_BASE_ROOT
  $env:CMETA_ROOT_MSVC = $env:CMETA_ROOT
}

$output = "build/$env:CI_PRESET"
$stage = "$output/stage"
$selectors = @('--preset', $preset, '--platform', $platform, '--compiler', $compiler,
               '--build-dir', "$output/slate")
slate doctor @selectors
slate build @selectors
if ($env:RUN_NATIVE_TESTS -eq 'true') {
  slate test @selectors | Tee-Object -FilePath "$output/slate-tests.log"
}
slate install @selectors --components runtime,dev --prefix $stage

if ($platform.StartsWith('android-')) {
  $readelf = Join-Path $env:ANDROID_NDK_TOOLCHAIN_DIR 'bin/llvm-readelf'
  foreach ($library in @('libdata_bind.so', 'libjinja_cmeta.so')) {
    $headers = & $readelf --program-headers --wide "$stage/lib/$library"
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
  profile = $env:SDK_PROFILE
  preset = $preset
  base_version = $env:SALTS_BASE_VERSION
  base = (Get-Content -LiteralPath "$env:SALTS_BASE_ROOT/sdk-restore-receipt.json" -Raw | ConvertFrom-Json)
  cmeta_ref = $env:CMETA_REF
  cmeta_version = $env:CMETA_VERSION
  native_tests = $env:RUN_NATIVE_TESTS
} | ConvertTo-Json -Depth 5 | Set-Content -LiteralPath "$stage/salts-utils-sdk-manifest.json" -Encoding utf8

$entries = @(Get-ChildItem -LiteralPath $stage -Force -Name | Sort-Object)
slate fs pack -C $stage "$output/salts-utils-sdk.tar" @entries
