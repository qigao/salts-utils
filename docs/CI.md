# Split SDK CI

The root workflow runs on pull requests, master updates and manual dispatch.
Each lane builds the full Slate graph and installs the resulting SDK. Native
lanes also run the formal Slate test suite. [Root workflow](../.github/workflows/ci.yml)

## Dependency inputs

- `VCPKG_CACHE_VERSION` and its matching infrastructure checkout select exact
  release descriptors resolved by the shared `resolve-release`/`locked` CLI.
- `SALTS_BASE_VERSION` selects a published stable Base manifest and SDKs. The
  release API digest, manifest size/hash and producer qualification must agree.
- `CMETA_REF` selects the immutable CMeta source commit. The SDK build adds a
  preset to the CI checkout that inherits CMeta's qualification preset with
  tests disabled. This preserves the target compiler settings and TSan
  instrumentation without requiring CNet, which CMeta uses in its own tests.
  The installed version must match `CMETA_VERSION`.
- `SLATE_VERSION` selects the Slate CLI release. Preparation downloads the
  release archives and verifies `SHA256SUMS`. Each lane installs its host CLI.
- The cache release supplies the original re2c and Lemon NuGet archives named
  by `cmake/*.lock.json`. `slate exec restore-build-tools` uses the shared
  restore helper to verify package identities and the host tools' companion files.

The preparation job invokes CMeta's exact-ref SDK input entry point. It uses
the dependency descriptors and matrix in the pinned CMeta checkout. It
downloads once and distributes the same verified blobs, generated locks and
infrastructure snapshot. The product build reads the restored roots from the
process environment.

## Matrix and host tools

The twelve shared profiles cover Windows x64 and ARM64 with MSVC and
LLVM-MinGW, Linux x64 and ARM64 with Clang and GCC, Linux x64 Clang TSan,
macOS ARM64, and Android ARM64 and x64. Both SDK builds use the matrix's Slate
platform and compiler. On MSVC ARM64, the `tests-msvc-arm64` preset keeps the
Release configuration with optimization disabled. [SDK build script](../.github/ci/build-utils-sdk.ps1)

Android builds use the host re2c and Lemon executables for grammar generation.
They install the Android SDK and check 16 KiB ELF LOAD alignment for every
staged shared library, including those supplied by upstream SDKs. Native lanes
run the build-produced `salts-idlc` to generate and exercise test fixtures.

## Artifacts and release boundary

`utils-sdk-<profile>-<commit>` contains the original installed SDK TAR. Its
manifest records source, profile, Base source/producer/hash, selected CMeta ref
and native-test scope. Diagnostics include the generated Ninja graph, compile
commands and the Slate test log. The lane uploads its SDK after the requested
build, test and installation checks succeed.

The historical manual NuGet publisher accepts immutable commit/tag and
preparation-run inputs from the old workflow. Future split SDK releases need
a new package version and qualified artifacts for the exact source.

## Build system migration

The project previously maintained parallel CMake and Slate graphs. Slate
became the source for compilation, fixture generation, test registration and
installation. This keeps one graph for all modules and adds relocatable
Slate package metadata. The SDK still ships the `Salts::` imported targets
and `IDL.cmake` used by existing CMake consumers. This allows downstream
projects to change build systems independently.

The pre-migration revision remains the rollback point for the producer build.
Use that revision with its matched SDK inputs in a separate worktree. Published
SDKs retain their original build metadata and release identities.
