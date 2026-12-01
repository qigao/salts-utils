# SaltsUtils

[![CI](https://github.com/qigao/salts-utils/actions/workflows/ci.yml/badge.svg?branch=master)](https://github.com/qigao/salts-utils/actions/workflows/ci.yml)
[![License: Apache 2.0](https://img.shields.io/badge/License-Apache_2.0-blue.svg)](LICENSE)

**Templates, schema-driven data binding and language integration for Salts.**

## Features and modules

| Module | Responsibility |
| --- | --- |
| [Mustache](mustache/) | Template rendering |
| [Jinja](jinja/) | CMeta-integrated template execution |
| [IDL / Schema](databind/) | Contracts, data shapes and the salts-idlc compiler |
| [DataBind](databind/runtime/README.md) | Dynamic/native binding and serialization |
| [Bindings](bindings/) | C++ facades and Lua/QuickJS integration |

## Quick start

```sh
git clone https://github.com/qigao/salts-utils.git
cd salts-utils
```

Start with [.env.example](.env.example), restore matching upstream SDKs and
load your local `.env` into the parent shell. Follow the
[build instructions](#restore-and-build) for your compiler's CMake user preset.
CMake does not load dotenv files or restore SDKs implicitly.

## Build with Slate

Run Slate from this directory using the project entry point in [slate.json](slate.json).
Restore SaltsBase, CMeta, and the vcpkg triplet for the selected compiler and
architecture. Slate reads the declared settings from your local
[.env](.env.example). Point `SLATE_RE2C_ROOT` and `SLATE_LEMON_ROOT` at the
extracted roots of the packages pinned in [cmake/](cmake/). Each root contains
`tools/<host-rid>/bin` and `tools/<host-rid>/share`.

```sh
slate doctor --preset release
slate build --preset release
slate test --preset tests --list
slate test --preset tests
slate run --preset tests --target mustache_json_example
slate test --preset benchmark --filter benchmark_
slate install --preset release --components runtime,dev --prefix out/slate-install
```

Use `debug` for a debug build and `debug-tests` for a debug test run.
On Windows, `debug-mingw` and `debug-msvc` select the compiler explicitly.
For `debug-msvc`, set `VSDEVCMD_BAT` and `VCPKG_INSTALLED_DIR_MSVC` in `.env`.
The vcpkg root must contain the `x64-windows` triplet with Lua and QuickJS
debug packages. Use `SALTS_BASE_ROOT_MSVC` and `CMETA_ROOT_MSVC` for matching
Debug MSVC SDKs. LLVM-MinGW uses `VCPKG_INSTALLED_DIR`, `SALTS_BASE_ROOT`,
and `CMETA_ROOT`.
The VS Code Slate extension can open this directory and select the `tests`
preset to browse and run the test targets.
Each suite can include its own `fixtures/module.json` for test libraries and
generated fixtures, and `scripts/module.json` for declared script tests.

The build uses Slate and Ninja with the declared re2c and Lemon executables.
The native test suite also runs the existing CMake script checks and the
Python 3 Wasm fixture generator. Use a Slate build that stages a module
tool’s runtime dependencies before running its tasks.

## Salts ecosystem

- [SaltsBase](https://github.com/qigao/salts-base): native primitives, NativeIO, parsers and foundational utilities.
- [CMeta](https://github.com/qigao/cmeta): reflection, components, CFlow and containers.
- [Salts CNet](https://github.com/qigao/salts-cnet): networking, TLS/DTLS and cryptography.
- [SaltsUtils](https://github.com/qigao/salts-utils): templates, IDL/Schema, DataBind and language bindings.

## Upstream dependency versions

Select the upstream SDK release through `VCPKG_CACHE_VERSION` in the parent
environment (for example, by loading the local `.env`). Use the same version
for the `VCPKG_CACHE_REPOSITORY_ROOT` checkout. Values contain the version
without the `v` prefix; missing variables fail rather than choosing `latest`.
The shared `resolve-release` entry point is required (not present in v0.1.2).

The per-triplet files in `cmake/dependencies/` are release descriptors. Their
historical `.lock.json` suffix is retained; `source.kind=github-release`
distinguishes them from generated literal URL/hash locks. Resolve the selected
release into the build directory before restoring it:

```sh
python "$VCPKG_CACHE_REPOSITORY_ROOT/scripts/restore-native-dependency.py" resolve-release \
  "cmake/dependencies/$VCPKG_TARGET_TRIPLET.lock.json" \
  --output-lock "build/dependencies/$VCPKG_TARGET_TRIPLET.lock.json"
python "$VCPKG_CACHE_REPOSITORY_ROOT/scripts/restore-native-dependency.py" locked \
  "build/dependencies/$VCPKG_TARGET_TRIPLET.lock.json" \
  --destination "build/dependencies/$VCPKG_TARGET_TRIPLET-$VCPKG_CACHE_VERSION" \
  --payload vcpkg_installed
```

Set `VCPKG_INSTALLED_DIR` to the reported root for the selected preset. The
resolver requires the published asset's SHA-256 digest; the existing restore
checks downloaded bytes and preserves immutable installations. Changing a
version never overwrites an old SDK. CMake does not load `.env` or download
the dependency SDK implicitly. Existing host-tool package locks remain exact.

CI selects local shared actions from the chosen infrastructure checkout.
PR and master defaults pin vcpkg-cache 0.1.9, SaltsBase 0.1.11 and the
immutable CMeta 0.1.12 source `abf6b803f1377c6e0354d75ef471ea3ce566a1e0`.
The existing prepare job distributes verified inputs to the full graph.
Manual dispatch can explicitly select another matched input set. No stale
repository variable or old SDK fallback.

This keeps consumer version policy in the environment, asset digests in the
upstream release, and generated restore locks in build inputs. Updating a
release no longer requires editing a digest table for every platform. SDK
manifests, compiler/ABI selection and product tests remain mandatory. To roll
back, choose the previous exact release and restore into its own directory.

`SALTS_BASE_VERSION` selects the exact installed SDK at `SALTS_BASE_ROOT`;
`CMETA_VERSION` selects the installed SDK at `CMETA_ROOT`. CMeta must itself be
built against the same Base version. Native platform/FS/process/parser/Unicode
facilities come from Base. CMeta, CFlow, CSTL and Plugin come from CMeta. The
product does not depend on the old monorepo SaltsCore SDK.

The 0.1.11 release candidate uses SaltsBase 0.1.11 and the exact CMeta
0.1.12 source qualified in qigao/cmeta#1363. The existing
`.github/ci/build-cmeta-sdk.ps1` source SDK entry builds that declared source
against the selected Base/cache inputs; its install path becomes `CMETA_ROOT`.
This is candidate source qualification, not a fallback or a claim that
CMeta 0.1.12 is already published. Release publication requires the actual
upstream tag to identify the same qualified source. The production SDK must
not use an unpublished or differently qualified dependency. JPEG/libyuv remain
owned by Media's direct consumers, not Utils.

All modules belong to the one `SaltsUtils` CMake project, whose version
identifies the SDK package. The root owns C11, C++17, extension modes and PIC;
module libraries have no independent VERSION/SOVERSION. Public compile
features remain on exported targets. The installed `IDL.cmake` helper retains
its generated targets' C11 requirement because it also runs in other projects.
Lua and QuickJS resolve directly from the selected vcpkg triplet without a
global dependency search prefix. Static binding consumers resolve Lua/QuickJS,
SaltsBase and CMeta for the targets they use before loading SaltsUtils.
On Unix, the root declares POSIX.1-2008 for C compilation so strict C11
retains the required `strdup` and `fileno` declarations.

## Repository ownership

Jinja keyword matching and DataBind boolean parsing reuse Base `vstr` views.
Mustache delimiter parsing, Jinja line comments and DataBind CIDR parsing use
the counted byte ranges in `core/scan.h`. Mustache output and DataBind XML
capture reuse `tstr_append()` to update their uniquely owned strings after
growth. Views are borrowed only for the call; no parser retains a new borrow.
Existing Unicode whitespace rules, Mustache vertical-tab/form-feed handling,
empty appends, error returns and allocator ownership remain unchanged.
This is shared primitive reuse; no performance gain is claimed without measurement.

This split repository owns Mustache, Jinja, IDL/Schema, the `salts-idlc` compiler,
DataBind and its format/native adapters, and the C++/Lua/QuickJS bindings.
Parsers, QueryVM, Unicode, Cron, operating-system primitives and media are Base
capabilities and are consumed through Base's existing targets. Networking and
TLS remain SaltsCNet capabilities; SaltsUtils does not duplicate their runtime.

IDL defines transport-neutral contracts, Schema defines data shape and
DataBind owns binding and serialization. They share one SaltsUtils package.
DataBind's binary format and fingerprint algorithm remain unchanged. The
existing namespaced Monocypher fingerprint source stays in `vendor/`; it is
not replaced by another hash algorithm during the migration.

Native UUID fields use Base's `uuid_t` byte array. Generated C codecs and
metadata retain the existing 16-byte wire representation. Regenerate outputs
with the matching compiler and rebuild consumers after switching SDK headers.

## Restore and build

Use the CMake user presets below. The retired Praktor `build.yml` referenced
drivers removed by the split migration and has been removed with them.

Load the local ignored `.env` into the parent shell before invoking presets.
Use `.env.example` for nonsecret fields; keep existing machine settings and
credentials local. CMake consumes explicit installation roots and does not
run vcpkg or load dotenv files. The shared restoration commands above first
resolve the selected cache release and then restore its URL/hash lock.
Set `VCPKG_INSTALLED_DIR` to the returned root, not an inferred path.
`ci-*-user` presets also use `SALTS_CI_VCPKG_INSTALLED_DIR`.

Base 0.1.4 provides the public thread-pool callback query required by the
current CMeta/CFlow SDK. To prepare CMeta from its current checkout, use its
normal product configure/build/install preset; point `CMETA_ROOT` at the
resulting `build/<preset>/stage`. The historical CMeta 0.1.003 monorepo SDK is
not interchangeable with this split SDK despite its CMake version of 0.1.3.

For Windows LLVM-MinGW, with the environment already loaded:

```sh
cmake --fresh --preset native-release-user
cmake --build --preset native-release-user
ctest --preset native-release-user --output-on-failure --no-tests=error
cmake --build --preset install-native-release-user
```

Use `gcc-release-user`, `llvm-native-release-user` or `msvc-release-user` with
matching compiler/ABI SDKs. Cross builds require a host `salts-idlc` and its
explicit Base/CMeta runtime roots through the existing `SaltsUtils_IDLC_*`
inputs. Tests belong to their owning modules. Runtime behavior is checked by
the formal executable suites; SDK configuration and installation use the
normal build graph, without nested consumer verification projects.

### Host generators

Re2c and Lemon are separate host tools. Their immutable package IDs, versions
and hashes are locked in `cmake/re2c.lock.json` and `cmake/lemon.lock.json`.
An authenticated feed can restore them through the existing shared helper.
Alternatively, select the original digest-qualified NuGet archives published
as assets of the chosen vcpkg-cache release, and explicitly set
`RE2C_ARCHIVE_FILE` and `LEMON_ARCHIVE_FILE`. The same helper validates package
identity and hashes; Lemon's executable, template and source receipt remain
paired. This is an explicit archive input, not an automatic retry or alternate
parser. Authentication, integrity and missing-input failures stop the build.

### Package consumption

The installed package requires the matching Base and CMeta roots and its
preinstalled dependency prefix. Lua and QuickJS are unconditional modules in
the complete graph; their existing `unofficial-lua` and `qjs` packages are
required when importing the exported target set.

### DataBind consumption

The exact public consumption target is **`Salts::DataBind`**:

```cmake
find_package(SaltsUtils CONFIG REQUIRED
  PATHS "$ENV{SALTS_UTILS_ROOT}" NO_DEFAULT_PATH)
target_link_libraries(app PRIVATE Salts::DataBind)
```

SaltsUtils exports the actual runtime and owns its internal dependency closure. Consumers do not assemble internal Core/CMeta/CFlow/format-adapter targets, introduce alternate target spellings, or manufacture aliases to conceal a missing export. There is one SaltsUtils installation and release, with no independent DataBind package/root or fallback lookup.

## Selected modules

### Plugin

Plugin runtime ownership is in the CMeta SDK. SaltsUtils consumes
`CMeta::PluginABI` / `CMeta::Plugin` for generated Plugin artifacts. Plugin
and CFlow remain independent; there is no public PluginCFlow subsystem.

### Filesystem and process dependencies

Native filesystem and process APIs come from SaltsBase's `Salts::Core`
(`<file/fs.h>` and `<file/process.h>`). CFlow I/O primitives belong
to `CMeta::CFlow`. SaltsUtils no longer builds or exports the removed
`Salts::CFlowFS` / `Salts::CFlowProcess` adapters or their `<cflow/fs*.h>`
and `<cflow/process.h>` headers.

### Mustache and Jinja CMeta

Mustache and Jinja CMeta have independent source, tests, documentation, and install headers. Jinja reuses the Mustache runtime through a one-way dependency rather than duplicating template execution machinery.

### Unicode

The Unicode component uses generated data with a fixed Unicode version and exposes UTF-8 scalar and identifier/whitespace property APIs without embedding template-engine semantics.

### IDL, Schema, DataBind and the Binary format compiler

`Salts::IDL` defines contracts and feeds the `salts-idlc` compiler. `Salts::Schema` owns Data-only shape/CMeta projection. `Salts::DataBind` owns native/dynamic binding, immutable BindingPlan execution and rollback. Binary is a format compiler that produces typed wire facts rather than changing IDL semantics.

**CMeta owns native type identity; IDL owns logical contracts; Schema owns data shape; DataBind owns binding.**

Detailed documentation:

- [IDL architecture](docs/IDL.md)
- [IDL compiler CLI options](databind/compiler/CLI_OPTIONS.md)
- [Database DDL generation design](docs/architecture/databind-database-ddl-generation.md)
- [DataBind ownership and adapter design](databind/runtime/README.md)

## Build and test

Use the repository root presets with the same profile as the installed Salts SDK. Build and install the complete SaltsUtils package, including DataBind and its compiler:

```sh
cmake --preset gcc-release-user
cmake --build --preset gcc-release-user
ctest --preset gcc-release-user
cmake --build --preset install-gcc-release-user
```

Windows can use `msvc-release-user` from a Visual Studio developer environment. The `databind/` subtree is a component, not an alternative standalone configure/install entry point.

Configuration fails on missing SDK roots, dependencies, generators and
unsupported sanitizer profiles. `CMakeOptions.cmake` declares `BUILD_TESTS`,
`BUILD_BENCHMARK`, `BUILD_EXAMPLES` and the existing `ENABLE_*`
sanitizer inputs. SDK versions and paths come from the parent environment;
use `--fresh` after changing them. The normal build graph and module CTests
cover generated messages, services, Binary wire values, Plugin leases and
public CMeta adapters; no nested consumer verification project is required.

### CI and releases

CI resolves exact Base/cache releases once and shares verified inputs across
the ten published Base profiles, including native ARM64, MSVC and TSan.
`CMETA_REF` explicitly selects the source-built CMeta product SDK while
`CMETA_VERSION` validates its installed package version. This is a declared
source SDK input during the split migration, not a fallback after failed
restoration. Android uses an explicitly built native IDL compiler with its
separate Base/CMeta runtime closure. Native lanes run the full CTest suite;
Android lanes cross-build and install, then check each installed shared library for ELF LOAD alignment of at least 16 KiB. Device execution requires a separate runner.

Each qualified SDK TAR records source, upstream versions/refs and Base producer
provenance. The historical NuGet publisher remains for historical immutable
release inputs; this migration does not republish old package versions. A new
SaltsUtils release must use a new version and the split SDK artifact contract.
See [CI details](docs/CI.md).

## Design rules

- Reuse Salts semantic/runtime contracts instead of introducing parallel ones.
- Keep ownership, capacity, backpressure, rollback, and error propagation explicit.
- Keep internal implementation decomposition behind the documented public consumption contract.
- Do not add compatibility aliases or hidden fallback paths for migrated capabilities.
- Keep package boundaries acyclic: Salts is the foundation; SaltsUtils is an extension consumer.

---

**Salts provides the semantics. SaltsUtils turns them into reusable higher-level tools.**

## Contributing

Open an issue for bugs or design proposals. Keep pull requests focused and
include reproduction steps and relevant CTest results. Follow
[AGENTS.md](AGENTS.md), keep tests with their owning module, and update API
documentation when behavior changes.

## License

SaltsUtils first-party code is licensed under the Apache License 2.0. See
[LICENSE](LICENSE). Bundled third-party software and data retain their upstream
licenses; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
