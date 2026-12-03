# SaltsUtils IDL

SaltsUtils 4.1 separates contract definition, data shape, binding, format, and
transport projection.

## Canonical ownership

```text
IDL      = logical contract truth
Schema   = Data-only shape truth
DataBind = logical/native binding truth
CMeta    = native C semantic truth            (Salts)
CSerde   = canonical token truth              (Salts)
CFlow    = execution truth                    (Salts)
Plugin   = module / loader / lease lifecycle  (Salts)
```

The retired model is:

```text
DataBind == IDL
```

There is no compatibility alias for that architecture.

## Contract vocabulary

```text
IDL
├── Data
│   ├── message
│   ├── enum
│   └── union
├── Interaction
│   ├── service
│   └── channel
└── Composition
    └── component
```

The public frontend is `Salts::IDL`. Parser nodes are frontend-private; the
compiler freezes one owned typed `IdlContract` before any projection runs.

`Salts::Schema` owns only Data-shape -> CMeta projection. Service, Channel and
Component do not belong to Schema.

## Compiler pipeline

```text
IDL source
  -> salts-idlc
  -> typed IdlContract
       |
       +-> DataBind binding compiler -> native binding inputs
       +-> format compiler           -> FormatPlan
       +-> transport compiler        -> TransportPlan
       +-> artifact compiler         -> Native / Plugin / WASM / OpenAPI / Mock
```

Slate builds `salts-idlc` from `databind/compiler/module.json`. Use it as a
`preTasks[].tool` in a native graph or point the consuming manifest at a native
SDK compiler for a cross build. List the schema and any projection config as
inputs and declare each generated file as an output.

CMake consumers use the installed `IDL.cmake` frontend.

`salts_idl_target()` accepts an optional `FOLDER` argument for IDE grouping:

```cmake
salts_idl_target(
  TARGET app_messages
  IDL "${CMAKE_CURRENT_SOURCE_DIR}/messages.schema"
  ARTIFACTS MESSAGE
  BINARY_CODEC
  FOLDER "generated/message")
```

For Contract-only C data types, select `TYPES` alone. This built-in
`salts_idl_target()` mode emits only a NativeSourceIR C11 header and exposes
an INTERFACE target linked to canonical Salts CSTL; it does not generate a
Binary `*_native.c`, admit BinaryFormatPlan, or invent wire offsets:

```cmake
salts_idl_target(
  TARGET native_contract
  IDL "${CMAKE_CURRENT_SOURCE_DIR}/native_contract.schema"
  ARTIFACTS TYPES)
target_link_libraries(app PRIVATE native_contract_types)
```

The generated header path is available as
`native_contract_TYPES_HEADER`, and the target as
`native_contract_TYPES_TARGET`. `TYPES` cannot be combined with transport or
other artifact selections because that would conflate the type representation
with their separate execution/binding ABI. Optional/nullable fields
retain exact per-field `has_*/is_null_*` C11 bool storage outside the CMeta
value graph. Under `DATABIND_NATIVE_ENABLE_CMETA` and
`DATABIND_NATIVE_ENABLE_DATABIND`, generated
`Record_native_state_bind()` publishes caller-owned
`DataBindNativeStateBinding` arrays mapping each state to its byte offset
and bit zero. The generator rejects non-byte or noncanonical bool
representations before modifying either output array. This is **state
metadata**, not an executable CMeta VALUE provider; stateful records remain
VIEW-only pending full canonical lifecycle and native MessagePlan admission.
Contract-only NATIVE Service
and PLUGIN function exports now use the exact NativeSourceIR Record/FunctionDesc
contract for admitted VALUE records. Their public CMake targets omit the
Binary serializer source when no codec/transport is requested. The Wasm host
wire bridge, typed-error Service, and presence/null overlays remain separate
explicit format/ABI work, not compatibility fallbacks.

Executable MESSAGE/WASM and formatted SOCKET/FLOWMQ generation still
requires explicit `BINARY_CODEC` where its wire/native source has not yet
adopted NativeSourceIR. NATIVE-only Service and PLUGIN-only Function exports
without a transport instead consume Contract-only VALUE records and do not
generate `*_native.c`. Optional/null/typed-error and non-VALUE shapes are
rejected before publication; mixed Plugin or Native with transports requires
explicit Binary. `ARTIFACTS TYPES` never admits `BINARY_CODEC`.

The folder applies to the aggregate target, its `_idl_codegen` target, and all
generated native, Plugin, Plugin client, or WASM library targets. Callers can
group different artifact and transport templates under separate folder paths.
Omitting `FOLDER` preserves the caller's `CMAKE_FOLDER`; specifying it without
a value is a configuration error. It affects only IDE organization, not output
paths, target names, dependencies, or generated content. IDE folders require
`set_property(GLOBAL PROPERTY USE_FOLDERS ON)` in the consuming project.

The `databind/idl` manifest builds sources from `core`, `contract`, `frontend`
and `parser`. The parser manifest owns the grammar generation tasks. Compiler
tests and generated fixtures belong to `databind/compiler/tests/<category>`.

Built-in templates live in `databind/compiler/templates/<category>`, with
categories `c`, `cpp`, `go`, `python`, `rust`, `typescript`, `reflection`, and
`sql`. The compiler manifest declares the resource copies and installation.
Build and installed resources retain this hierarchy under
`bin/templates`; for example, the C header template is now
`templates/c/c_structs.mustache`. Built-in language selection uses these paths
automatically; explicit `--template` paths must use the new locations.

The old `databindc` compiler identity is removed without alias.

## Binding compilation

Final `DataBindBindingPlan` is deliberately compiled by the DataBind runtime,
not serialized as a fake static compiler artifact. Its compilation joins:

- logical DataBind reflection;
- a compile-time projection adapter;
- generated canonical native bindings;
- current CMeta Function/Data descriptors.

The build-time binding compiler therefore owns only immutable native-binding
inputs such as presence/null maps and typed-error binding metadata. It does not
own transport state, FunctionMeta identity, Plugin lifecycle, or format
semantics.

## Format boundary

Binary is one format compiler/backend, not the IDL.

```text
IdlContract
   +
databind_binary_format_plan
   -> BinaryLayoutIR / BinaryLayoutPlan
   -> binary / socket / FlowMQ lowering
```

Binary field ordering, fixed/group/variable-data admission, wire sizes,
cursor metadata, reader names and C codegen profiles are computed by the Binary
format pass, not by the IDL frontend.

Concrete JSON/XML/YAML/CSV parsers own syntax and expose CSerde contracts.
DataBind consumes CSerde; it does not duplicate format parsers.

## Transport / artifact boundary

Transport and artifact axes remain orthogonal:

```text
TRANSPORT: HTTP | RPC | SOCKET | FLOWMQ | MQTT | WEBSOCKET
ARTIFACT:  TYPES (Contract-only) | NATIVE | PLUGIN | WASM | OPENAPI | MOCK
```

Transport runtimes keep sessions, queues, reconnect, TLS, routing and
backpressure. Plugin publication consumes the Salts-owned Plugin ABI; it does
not define another Service model.

### Contract-only PLUGIN artifact

A plugin-only target uses the same canonical CMeta FunctionDesc and
`DataBindNativeExecution` as NATIVE Service, publishing strongly typed
`Record` request/response values directly through the Salts Plugin ABI.
The generated client borrows Function exports only while its acquired Plugin
lease remains valid, validates both FunctionDesc and FunctionAbi, and releases
the lease on close. It does **not** publish a Binary codec or a synthetic
DataBind catalog interface. Use `BINARY_CODEC` explicitly to request the
separate legacy wire/catalog artifact.

```cmake
salts_idl_target(
  TARGET calculator
  IDL "${CMAKE_CURRENT_SOURCE_DIR}/calculator.schema"
  COMPONENT "Example.Calculator"
  VERSION "1.0.0"
  ARTIFACT_NAME "calculator"
  ARTIFACTS PLUGIN
  SOURCES calculator_business.c)
```

### Contract-only Plugin and Wasm Component

Contract-only `ARTIFACTS PLUGIN` emits the NativeSourceIR `Record` type
and exact CMeta FunctionDesc/FunctionAbi provider and lease-based typed client,
with no Binary `*_native.c` companion. The Plugin DSO and client are qualified
through actual registry load, lease ownership, typed invocation, quiescence
and unload, in both build-tree and installed SDK consumers.

A no-codec `ARTIFACTS WASM` selection uses the same Contract-owned CMeta
Function ABI. In the first executable Component slice the Core `list<u8>`
envelope carries ordered `uint32` fields encoded as 4 little-endian bytes
per field, independent of the generated C record's padding or DataBind
BinaryFormatPlan. The response envelope is a little-endian i32 status plus,
on success, the ordered response fields. Every request and response member
must be a required `uint32` with no default, optional, null, collection,
typed error or nested record; other shapes fail before publication rather
than being projected as an undocumented wire ABI. The host and guest use
canonical `Record` and `Record_native_cmeta_value_bind` declarations, not
Binary `Record_t`, `*_BLOCK_LENGTH`, wire views or builders.

`ARTIFACTS PLUGIN WASM` can share the no-codec type header; a formatted
transport still requires an independently explicit Binary admission. Public
`salts_idl_target()` no-codec Plugin/Wasm sources must not include or link
`*_native.c`. Installed TurboWasm::Component runtime qualification uses
the published Core Wasm fixture to execute the same u32 Component envelope.

### NATIVE Service artifact

`ARTIFACTS NATIVE` publishes the generated Service metadata and executable
adapters on the generated native target. Business implementations remain normal
native target inputs: a build may attach them to the generated NATIVE target
with ordinary CMake target composition, while Plugin keeps its dedicated
`SOURCES/LIBRARIES` convenience contract.

One NATIVE Service artifact publishes the canonical operation identity and
execution capability together:

```text
FunctionDesc / FunctionAbi
DataBindServiceNativeBinding
DataBindNativeExecution
generated Request -> Response CFlow typed projection
```

The CFlow projection reuses the same FunctionDesc/FunctionAbi and exact native
execution descriptor. It does not generate a second unary reflected function,
and typed-error/async shapes that are not admitted fail closed.

## Public targets

```text
Salts::IDL
Salts::Schema
Salts::DataBindProducer
Salts::DataBind
Salts::DataBindPlugin
Salts::Bindings
Salts::BindingsCpp
Salts::Lua       # optional
Salts::QuickJS   # optional
```

`CMeta::PluginABI` and `CMeta::Plugin` come from the exact CMeta SDK.
`Salts::Schema` (`schema_cmeta.h`) depends publicly only on `CMeta::CMeta` (with link-only `Salts::Core`) and forward-declares `IdlContract` / `IdlField` rather than pulling `idl_contract.h` into pure schema-lowering consumers; callers that construct `IdlContract` / `IdlField` values include `idl_contract.h` explicitly.

There is no `Salts::DataBindSchema`, `Salts::CBind`,
`CMeta::PluginCFlow`, or `CMeta::PluginCFlowABI` compatibility target.
