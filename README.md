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

Copy [.env.example](.env.example) to `.env` and restore the upstream SDKs for
your compiler and architecture. See [Upstream dependency versions](#upstream-dependency-versions).

## Build with Slate

The project uses [Slate 0.1.23](https://github.com/qigao/slates-build/releases/tag/v0.1.23),
Ninja and Python 3.12. Run commands from the repository root. Slate reads the
declared settings from `.env`. A value in the parent process takes precedence.
Linux and macOS builds also require `llvm-ar` on `PATH`.

```sh
slate doctor --preset release
slate build --preset release
slate test --preset tests --list
slate test --preset tests
slate run --preset tests --target mustache_json_example
slate test --preset benchmark --label bench
slate test --preset benchmark --filter benchmark_data_bind_native
slate install --preset release --components runtime,dev --prefix out/slate-install
```

Pass the same `--platform` and `--compiler` to each command when selecting an
explicit toolchain, for example `--platform linux-x64 --compiler clang`.
Windows x64 MSVC uses the `release-msvc` and `tests-msvc` presets. MSVC ARM64
uses `release-msvc-arm64` and `tests-msvc-arm64` with optimization disabled
in the Release configuration. Point `VSDEVCMD_BAT`, `VCPKG_INSTALLED_DIR_MSVC`,
`SALTS_BASE_ROOT` and `CMETA_ROOT` at the matching tools and SDKs. Select the
SDK prefix for that compiler and architecture. `debug-msvc` selects the x64
Debug CRT and requires Debug MSVC SDKs. `debug-mingw` selects LLVM-MinGW x64,
and `debug-tests` enables tests for the selected debug toolchain.

Use `tsan` or `asan-ubsan` with the corresponding Clang SDKs on Linux x64.
For Android, use `release` with `--platform android-arm64 --compiler clang`
or `--platform android-x64 --compiler clang`. Set `ANDROID_NDK_TOOLCHAIN_DIR`
to the NDK's host `toolchains/llvm/prebuilt/<host>` directory. Cross builds
produce an Android `salts-idlc`; run the compiler from a native SDK when
generating code on the host.

The VS Code Slate extension can select `tests` to browse and run native
suites. The CMake SDK compatibility check `test_idl_host_command` needs CMake
3.27 or newer. Module manifests register all fixtures and tests.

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
version never overwrites an old SDK. The build consumes the selected SDKs
and the exact host-tool package locks.

CI selects local shared actions from the chosen infrastructure checkout.
PR and master defaults pin vcpkg-cache 0.1.9, SaltsBase 0.1.15 and the
immutable CMeta 0.1.13 source `dd605c8bd37381a93fdcb0fa38f2d00ae6ce614f`.
The existing prepare job distributes verified inputs to the full graph.
Manual dispatch can explicitly select another matched input set. No stale
repository variable or old SDK fallback.

This keeps consumer version policy in the environment, asset digests in the
upstream release, and generated restore locks in build inputs. Updating a
release no longer requires editing a digest table for every platform. SDK
manifests, compiler/ABI selection and product tests remain mandatory. To roll
back, choose the previous exact release and restore into its own directory.

`SALTS_BASE_VERSION` selects the exact Base SDK. Restore it for the chosen
compiler, architecture and configuration. Use `CMETA_REF` to select the
CMeta source that builds against that Base SDK. SaltsUtils imports the
installed `share/slate/<target>/pkg.json` files emitted by the two producers.

Copy the restored Base SDK into a fresh prefix with `slate fs copy-dir`.
Build CMeta from the pinned source against the restored Base SDK and install
its `runtime,dev` components into the new prefix. Set `SALTS_BASE_ROOT` and
`CMETA_ROOT` to this prefix so both package manifests resolve shared runtime
files to one path. Keep a separate prefix for each version and toolchain.
`.github/ci/build-cmeta-sdk.ps1` performs these steps for each CI profile.

The version in `slate.json` identifies the SDK. The manifests build C11 and
C++17, keep Unix library code position-independent and declare the POSIX
APIs used by strict C sources. Slate's vcpkg provider resolves Lua and QuickJS
from the selected triplet. An empty `install` record lets the provider stage
the headers, link libraries and licenses for the SaltsUtils SDK.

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

## Host generators

Restore re2c and Lemon from the versions pinned in `cmake/re2c.lock.json`
and `cmake/lemon.lock.json`. `slate exec restore-build-tools` uses the shared
helper from `VCPKG_CACHE_REPOSITORY_ROOT` to verify the package identities,
hashes and host files. To use the original archives from the selected
vcpkg-cache release, pass `--re2c-archive` and `--lemon-archive` after `--`,
or export `RE2C_ARCHIVE_FILE` and `LEMON_ARCHIVE_FILE` in the parent shell.
Set `SLATE_RE2C_ROOT` and `SLATE_LEMON_ROOT` to the respective receipt roots.
Each root contains `tools/<host-rid>/bin` and `tools/<host-rid>/share`.

## Consume the installed SDK

Slate consumers import the installed development manifests and use their
target names in `deps`. For DataBind, declare `SALTS_UTILS_ROOT` under `env`
and add `${envPath:SALTS_UTILS_ROOT}/share/slate/data_bind/pkg.json` to
`libraries`. Use `data_bind` in the consumer's manifest. Add the matching
Base and CMeta targets when calling APIs owned by those libraries.

CMake consumers can continue using the installed `SaltsUtils` package and
`salts_idl_target()` helper. Resolve the matching Base, CMeta and any Lua or
QuickJS targets used by the consumer before importing SaltsUtils. CMeta 0.1.13
publishes Slate metadata, so CMake builds need to supply the matching `CMeta::`
targets themselves.

```cmake
find_package(SaltsUtils CONFIG REQUIRED
  PATHS "$ENV{SALTS_UTILS_ROOT}" NO_DEFAULT_PATH)
target_link_libraries(app PRIVATE Salts::DataBind)
```

Both entry points use the same installed DataBind runtime and headers.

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

## CI and releases

CI resolves exact Base/cache releases once and shares verified inputs across
the twelve published Base profiles, including native ARM64, MSVC and TSan.
`CMETA_REF` explicitly selects the source-built CMeta product SDK while
`CMETA_VERSION` checks its installed version. Native lanes run the full Slate test
suite. Android lanes cross-build, install and verify that every installed shared library has at least 16 KiB ELF LOAD alignment.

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
include reproduction steps and relevant Slate test results. Follow
[AGENTS.md](AGENTS.md), keep tests with their owning module, and update API
documentation when behavior changes.

## License

SaltsUtils first-party code is licensed under the Apache License 2.0. See
[LICENSE](LICENSE). Bundled third-party software and data retain their upstream
licenses; see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
