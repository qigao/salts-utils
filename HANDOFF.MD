## Independently staged Slate SDKs

The linked-SDK Slate build stages SaltsBase and CMeta in separate prefixes.
DataBind exports `libdata_bind.dll` and carries exact package references to
SaltsBase and CMeta. The platform manifests use SaltsBase's
C++ runtime on LLVM-MinGW and Android. Base 0.1.17 also exposes these files
through SDK metadata, so a separate toolchain path causes a Slate staging
collision when DataBind imports the same runtime through the Base packages.

## Historical SDKs with flattened dependencies

- Base and CMeta package manifests resolve link inputs and runtime files
  relative to their own install prefix. CMeta's package metadata includes
  transitive Base runtime paths. Pointing each manifest at a separate copy
  of the same Base DLL makes Slate report a runtime staging collision.
- Copy the verified Base installation to a toolchain-specific prefix and
  install CMeta there against that Base version. Use the new prefix for both
  `SALTS_BASE_ROOT` and `CMETA_ROOT`. The CI helper applies this composition
  and preserves the Base restore receipt. A local Windows x64 LLVM-MinGW run
  of the helper verified the Base DLL hash and passed `test_mustache_xml`.
- The root package imports also expose a build-order dependency for native
  code generation. Slate's task tool edge must wait for the executable and
  its staged DLLs. The focused `test_databind_component_candidate_codegen_content`
  reproduced the missing-DLL startup failure on Slate 0.1.21 and passed with
  [Slate #18](https://github.com/qigao/slates-build/pull/18).
- With the composed Windows x64 SDKs, `slate test --filter test_mustache`,
  `slate test --label jinja` and
  `slate test --filter test_databind_component_candidate_codegen_content`
  passed under `tests` with LLVM-MinGW and `tests-msvc` with MSVC.
- DataBind imports the `salts_parser_regex` SDK from Base 0.1.15. The
  `test_data_bind_validation_plan` suite passed on each Windows x64 toolchain
  using `<salts_parser/regex.h>`. The complete `slate build`, `slate test`
  and `slate install --components runtime,dev` also passed with Slate 0.1.22
  using the same presets. Both toolchains passed 188 test targets.

- On ELF targets, the linker can resolve the shared libraries needed by
  `libjinja.so` during linking. Slate 0.1.22 stops dependency traversal
  at shared libraries and stages their indirect runtime files on separate
  edges. Jinja's tests, fixtures and benchmark declare Base's `unicode`
  package directly so the linker uses the installed file. The GCC ARM64
  failure showed that a runtime alias alone can start staging too late.
  [CI diagnostics](https://github.com/qigao/salts-utils/actions/runs/46835244342)
- Slate 0.1.23 derives the Lua and QuickJS development files from the
  installed vcpkg triplet when it exports the binding SDKs.
  Keep POSIX `-lm` in `linkFlags` so it follows the static archives.
  Windows x64 LLVM-MinGW passed all 188 test targets with the automatic
  mappings. Windows x64 MSVC and Android x64 built and installed SDKs with
  matching Lua and QuickJS package metadata. On Slate 0.1.22 the same
  manifests fail during development SDK export with `SDK export has no install mapping`.

## Android shared-library alignment

The 0.1.11 Android DataBind library had 4 KiB ELF LOAD alignment in both
published archives. The Android link options now request 16 KiB pages.
CI inspects every installed shared library with the NDK's llvm-readelf before
archiving the SDK. This check applies to the target artifact on the build host.
On a Windows host, set `LLVM_MINGW_ROOT` in the process environment before
building the pinned CMeta SDK for Android. Slate selects the host toolchain
alongside the Android NDK toolchain. The Android x64 install passed the 16 KiB
ELF LOAD check for all five shared libraries.

# Root CMake ownership and dependency isolation

- All modules belong to the root `SaltsUtils` project. Its C11/C++17,
  extensions-off and PIC settings replace repeated target settings. Public
  compile features and symbol/linker settings remain. The installed
  `cmake/IDL.cmake` helper keeps generated targets' C11 requirement because
  it also runs in consumer projects. Its Plugin `VERSION` argument identifies
  a runtime contract, not a CMake project or library ABI version.
- The unused croar wrapper no longer declares a second project. The target
  helper no longer accepts library VERSION/SOVERSION. No standalone validation
  project was added; qualification uses the existing root presets and tests.
- SaltsBase 0.1.6's installed configuration unconditionally resolves JPEG and
  libyuv. The previously selected CMeta 0.1.6 binary pins that same Base version,
  so changing only the consumer's Base version is invalid. The authorized
  replacement is released Base 0.1.8 plus the repository's declared CMeta
  source SDK at `679710f7e3312811efdd92494744a2499286a6a5`, built against that
  Base using `.github/ci/build-cmeta-sdk.ps1 -Preset llvm-mingw-x64-release-user`.
  CMeta's product version remains 0.1.6; its installed configuration now requires
  Base 0.1.8. This is a declared source SDK composition, not a new CMeta binary
  release or a dependency fallback. The SDK is installed independently under
  `build/dependencies/cmeta-0.1.6-base-0.1.8-679710f7-windows-llvm-mingw-x64`;
  its `sdk-restore-receipt.json` records source and upstream inputs.
- Local `.env` selects Base 0.1.8 and that CMeta SDK and records the immutable
  CMeta ref. Previous SDK directories, credentials and other machine settings
  are preserved. The Base SDK archive was verified during the preceding CNet
  release; its original restoration receipt is
  `../salts-core/build/release-0.1.12/base-sdk-receipt.json`.
- Lua and QuickJS use required package resolution under the selected vcpkg
  triplet's own package directories. A fresh configure has zero JPEG/libyuv
  package lookups and cache entries; no global CMAKE_PREFIX_PATH is injected.
  Keep Media dependency discovery with direct Media consumers.

# Verification

- Used a task-owned worktree with the original pending changes and the cleanup
  applied, the same LLVM-MinGW compiler and vcpkg-cache 0.1.3 installation, the
  released Base 0.1.8 SDK and the declared CMeta source SDK. The original shared
  build caches and other worktrees were not reconfigured.
- Configure: `cmake --fresh --preset native-release-user
  -DCMAKE_EXPORT_COMPILE_COMMANDS=ON`. The actual command additionally wrote a
  JSON CMake trace to `build/cmake-cleanup/trace.jsonl` in this checkout.
- Build: `cmake --build --preset native-release-user --parallel 8` passed.
  `ctest --preset native-release-user --output-junit <report>` passed 188/188
  in 13.84 seconds, with zero JUnit failures/errors/skips. Installation through
  `cmake --build --preset native-release-user --target install` also passed;
  the prefix stayed inside the task worktree.
- Compared clean pre/post generation using the same selected SDKs: all 188
  CTest commands and properties remain identical, and all 606 compilation
  commands retain their source and non-standard flags. Only language extension
  mode changes are expected. The trace has one source project (`SaltsUtils`);
  CMake's five generated compiler probes are not repository projects.
- The first full CI run (`43398528757`) exposed that Unix IDL `strdup` calls
  depended on GNU language mode to reveal their declarations. Android's Linux
  host IDL build failed at the same source file. The root now explicitly selects
  `_POSIX_C_SOURCE=200809L` for C compilation on Unix, also covering compiler
  tests' `fileno` call. The existing compiler source guard accepts this same
  value. Strict C11 remains enabled; no test or error diagnostic is suppressed.
- Evidence is under `build/cmake-cleanup/`: `generation-audit.json`,
  `configure.log`, `build.log`, `ctest.log`, `ctest.xml`, `install.log` and saved
  installed package/export files. Local runtime qualification covers Windows
  LLVM-MinGW x64; other platforms require their formal CI lanes.

# SaltsUtils 0.1.4 release

- The cleanup's final source at `1b369ec81c1b2475d4283a5032bd926d7b374ea8`
  passed all ten profiles in CI run `43399268079`: eight complete native
  CTest/build/install lanes and two Android cross-build/install lanes.
- Version 0.1.4 uses the existing split SDK TAR release contract, with a fresh
  exact-version CI run before publication. CMake and vcpkg product versions
  advance together; Base 0.1.8, CMeta 0.1.6 at the declared immutable ref and
  vcpkg-cache 0.1.3 remain separate dependency identities.
- The historical manual NuGet workflow expects the former preparation/package
  layout. Publish the qualified original `utils-sdk-<profile>-<commit>` TARs
  with a manifest and SHA256SUMS, following the preceding split SDK releases.
  Check installed versions, source/dependency provenance, original artifact
  digests and all native JUnit reports. Do not rebuild, repack or alter old
  release assets, and do not claim Android device execution.


# Empty Service DTO audit at 0.1.4 (2026-11-17)

- Source checkout `7b17781593c4f74e1791f8c8633a66e561b1db85` matches the
  source recorded in TurboRaft's selected SaltsUtils 0.1.4 SDK manifest.
- `databind/runtime/data_bind_binding_plan.c` finds request/response root
  parameters before iterating fields, but marks their parameter ownership
  inside those loops. With zero fields, the final unused-parameter check
  rejects an existing root parameter as outside the Service contract.
- Empty records are explicitly unsupported by the Contract-only Native IR
  validator (`databind/compiler/native_source_ir.c`) and its existing
  `test_projection_registry.c` regression. The Mustache C struct templates
  instead emit an empty struct for an empty message, which is not portable C11.
  Supporting no-argument Services therefore requires a consistent native
  representation contract, generator behavior and root-parameter admission;
  changing only the ownership flag does not complete that support.
- This was a source audit. No production source or `.env` selections changed.
  Existing native-release-user cache still selects Base/CMeta 0.1.4, while
  `.env` selects Base 0.1.8 and CMeta 0.1.6; no stale-cache tests were run and
  no build/test pass is claimed. A later implementation must fresh-configure
  with the selected environment and extend the owning formal test suites.


# SaltsUtils 0.1.5 empty-message refactor

- Empty C records now have one `_empty_storage` byte and zero logical fields in
  both NativeSourceIR and Binary-backed C generation. C11/C++17 layout agrees;
  canonical MessagePlan decode/encode emits only MAP_BEGIN/MAP_END. Nonempty
  record layouts and existing Service function signatures are preserved.
- NativeSourceIR units bind the existing canonical complete Struct value.
  Empty values have no field projection or state overlay. CMeta's bounded
  reflection contract requires a nonempty field projection; changing that SDK
  contract is unnecessary for a complete zero-field value. Metadata still
  borrows the caller-owned binder at a stable address until plan destruction.
- Service roots are claimed before field iteration. The request remains owned
  by `frame.request`, rather than being initialized again through parameter
  slots. Response roots retain their existing OUT-slot ownership. Unclaimed
  parameters still fail admission.
- Adding the empty-record template exposed a Mustache bytecode bug: insertion
  changes the instruction-buffer length before the encoded jump width was
  measured. Cache the jump length/width before insertion for ordinary and
  inverted sections. The new boundary regression failed before this fix and
  passed afterwards; it checks body lengths 0..300 with empty/nonempty lists.
- Formal coverage extends existing targets with Native IR C11/metadata checks,
  generated Message C/C++ layout and token round trips, and generated HTTP/RPC
  Service plans for Empty->Empty (typed error), Empty->Status and Status->Empty.
- Loaded only the existing `.env` dependency selections: Base 0.1.8, declared
  CMeta 0.1.6 source SDK and vcpkg-cache 0.1.3. No `.env` fields or SDK roots were
  changed. Product/CMake and vcpkg versions are 0.1.5; obsolete OLD policies are
  removed, with no public ABI epoch or compatibility branch added.
- `cmake --fresh --preset native-release-user`, the complete
  `cmake --build --preset native-release-user`,
  `ctest --preset native-release-user --output-on-failure --output-junit empty-dto-ctest.xml`
  and `cmake --build --preset install-native-release-user` passed locally.
  CTest: 188/188, no failures/errors/skips, 6.07 seconds. The formal Plugin DSO
  regression verifies that request-root storage remains separate from slots.
- Release qualification uses the existing ten-profile split SDK CI and original
  SDK TAR bytes. This commit's remote CI and publication receipts are recorded
  under ignored `build/` after qualification; publication must not rebuild or
  repack producer SDKs. Android qualification remains cross-build/install only.

# Slate native build

- `slate.json` and the owning modules’ manifests declare the Jinja and IDL
  grammar generators, generated DataBind fixtures, and the native test suite.
  Use `slate test --preset tests --list` to compare test registration with the
  existing CMake suite. The `benchmark` preset includes the two registered
  benchmarks.
- TinyTest auto-detects terminal output, so OpenIDEA's captured Run output
  needs TinyTest's `--color` argument. The six Mustache suites declare it in
  `test.args`. All six passed with their original ANSI status colors under
  redirected stdout using the `debug-mingw` preset.
- Extract re2c and Lemon from the package archives verified by
  `cmake/re2c.lock.json` and `cmake/lemon.lock.json`. Set `SLATE_RE2C_ROOT` and
  `SLATE_LEMON_ROOT` to the package roots. Both host tools resolve using
  `tools/<host-rid>` independently of the target SDK architecture.
- On a clean Windows build, code generation must wait for `salts-idlc` and
  its staged runtime DLLs. The Slate Ninja task dependency on the tool’s
  module alias fixes a missing-DLL start failure that can otherwise be masked
  by another `libsalts.dll` on `PATH`. Verified with a serial Ninja build
  with the installed Slate directory excluded from `PATH`.
- `debug-msvc` uses `VCPKG_INSTALLED_DIR_MSVC`, `SALTS_BASE_ROOT_MSVC`, and
  `CMETA_ROOT_MSVC`. The LLVM-MinGW cache contains only its own triplet, and
  the shared MSVC cache lacks the Lua and QuickJS ports used here. The local
  MSVC preset uses the SaltsUtils manifest's `vcpkg_installed/x64-windows`
  tree with SaltsBase 0.1.8 and the pinned CMeta 0.1.8 source built in Debug.
  This resolved both the missing triplet and the CRT mismatch from Release
  SDKs. The MSVC build and the six Lua, QuickJS, and Mustache suites passed.

# Slate producer cutover

- SaltsUtils now uses the published Slate 0.1.21 for build, test, install and
  CI. The SDK also installs the CMake `Salts::` targets and `IDL.cmake` for
  existing consumers. CI builds the pinned CMeta SDK through its upstream
  product presets and keeps the lock paths required by its input helper.
- A clean build with the released CLI reproduced Windows error `0xc0000135`
  in a DataBind generator. Slate's task edge depends on the executable file.
  The module alias stages the DLL, so the executable alone can become ready
  first. In `third_party/module.json`, the Core import library and DLL now
  share one task output edge. Unix links to the staged Core shared library.
  The content-only ComponentProvider test declares its code generator as a
  `runtimeDeps` entry, which makes the filtered test build the fixture.
  Verified the filtered test from a clean LLVM-MinGW directory with other
  `libsalts.dll` directories removed from the process PATH.
- The released CLI validates the development package at install time. Base,
  CMeta, Lua and QuickJS mappings satisfy the exported link and header paths.
  The artifact naming template preserves the LLVM-MinGW `lib` DLL prefix.
- Windows x64 LLVM-MinGW and MSVC full Slate suites each passed 188/188.
  `slate test --list` matches the CMake reference's 188 test names. The
  benchmark preset matches all 191 names in the prior benchmark configuration,
  and the three registered benchmarks passed with the matching MinGW SDKs.
- Android ARM64 and x64 built and installed with NDK 28.2.13676358. Both
  DataBind and Jinja have 16 KiB ELF LOAD alignment. The x64 run also used
  `.github/ci/build-utils-sdk.ps1` to produce the SDK TAR.
- The LLVM-MinGW SDK contains all 67 original header and runtime paths.
  The DataBind and Jinja DLL export names and ordinals matched the CMake
  reference for 288 and 30 symbols respectively. The existing Slate project
  rebuilt and ran against the relocated SDK. TurboDB configured against
  `SaltsUtils 0.1.11 EXACT` and linked `turbo_orm` using the same SDK.
  The installed `salts-idlc` passed the CLI gates. Verification artifacts
  are in `out/slate-migration-*` and `build/slate-migration*`.
- In PR #794's third CI attempt, the macOS job requested the attempt-3
  shared-inputs artifact. Only the successful preparation job's attempt-1
  artifact existed. The Slate workflow passes the artifact name through the
  preparation job output so a lane rerun can retrieve the verified inputs.

## CMeta 0.1.13 SDK

- CMeta v0.1.13 at `6ff225143afee9beb66270c0dcf7992cbf895a5d` uses the
  selected SaltsBase 0.1.11 and vcpkg-cache 0.1.9 releases. Its preparation
  helper supplies the twelve CI profiles and their Slate selectors. The
  CMeta SDK build inherits the upstream preset with tests disabled in the
  CI checkout. It keeps the compiler and TSan settings while dropping the
  CNet test dependency. [CMeta release](https://github.com/qigao/cmeta/releases/tag/v0.1.13)
- Slate 0.1.21 passes the archive command through a response file. The Linux
  GCC and macOS presets use `llvm-ar` like CMeta. On macOS the workflow adds
  the archiver alone to PATH so the graph selects Apple Clang.
- A long Windows build directory reproduced a failure in the FlowMQ and
  socket projection fixtures. The backend appends a temporary suffix to the
  compiler's staged filename. The failed FlowMQ path was 261 characters.
  The same command succeeded with a shorter directory. The CI product graph
  uses `build/<preset>/slate` to keep the generated paths short.
- Windows x64 LLVM-MinGW and MSVC passed all 188 tests and installed
  `runtime,dev` with Slate 0.1.21. The MinGW run used the published CMeta SDK,
  then passed again through the CI preparation, source SDK and packaging
  scripts. MSVC used the matching source SDK. The MinGW DataBind and Jinja
  DLLs retain the previous 288 and 30 named ordinal exports.
- Android ARM64 and x64 cross-built with NDK 28.2.13676358 and produced SDK
  archives. Every DataBind and Jinja ELF LOAD segment had 16 KiB alignment.
- The first Slate matrix passed Linux Clang/GCC on both architectures,
  Linux x64 TSan, Windows LLVM-MinGW on both architectures, Windows MSVC x64
  and both Android cross-builds. The TSan diagnostics recorded
  `-fsanitize=thread` for all 106 CMeta and 660 SaltsUtils compile commands.
  [Slate CI #1100](https://github.com/qigao/salts-utils/actions/runs/46750662725)
- The Windows MSVC ARM64 job in CI #1100 reported 164 passed and 24 failed.
  The shared `tests-msvc` preset compiled SaltsUtils with `/O2`. The prior
  CMake job used the same MSVC version with `/Od /DNDEBUG` and passed all 188
  tests. The `release-msvc-arm64` preset restores that Release setting and
  `tests-msvc-arm64` inherits it for CI. The follow-up native ARM64 job
  passed 188 tests with `/Od /DNDEBUG /MD` in the generated compile commands.
  [ARM64 follow-up](https://github.com/qigao/salts-utils/actions/runs/46753219926/job/143022492272)
- The Linux Clang x64 SDK from the first Slate run exported 45
  `databind_private_crypto_*` symbols beyond the original CMake export
  table. The Monocypher target uses Slate's `symbolVisibility: hidden` option
  to carry over CMake's private visibility setting. A rebuilt Android ARM64
  DataBind library removed those 45 exports and retained all other symbols.

## SaltsUtils 0.1.15 candidate

- Slate 0.1.25 reads Lua and QuickJS ports through `provider.root` and
  `provider.port`. The previous `kind: external` declaration with a `package`
  field fails during configuration with this CLI.
- `cmeta-release.py prepare` verified all twelve CMeta 0.1.14 assets from
  producer `46994301272` attempt 2. The Windows x64 LLVM-MinGW restore
  verified the archive receipt against the released SaltsBase 0.1.16 SDK.
- The existing `build-utils-sdk.ps1` entry point passed `doctor`, the full
  build, all 188 formal Slate tests, installation and archive packaging on
  Windows x64 with LLVM-MinGW. The resulting DataBind and Jinja manifests
  carry their exact Base and CMeta dependency versions. The local archive is
  a candidate for qualification by CI from a clean release commit.

## Slate SDK 与 IDL 前端

- 发布版本取自目标提交的 `slate.json`。主机工具和 triplet 锁移到 `slates/dependencies`。`test_idl_host_command` 使用构建树中的 `salts-idlc`，在含空格的目录生成 Binary 头文件和源码。在 0.1.14 开发线上，使用当时 CI 固定的 Slate 0.1.23，本机 LLVM-MinGW 测试及 SDK 安装通过。
