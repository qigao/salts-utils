# Native workspace and row-budget accounting

Refs: qigao/turbodb#58, qigao/turbodb#56, SaltsUtils #99/#111.

DataBind is a SaltsUtils component. Consumers use only `Salts::DataBind` from
an explicitly selected SaltsUtils installation. There is no separate package,
root, alternate target, CBind fallback or second decoder.

## Prepare before source dispatch

`data_bind_native_probe_workspace_size(max_depth, &bytes)` returns checked
traversal capacity for any base address. `data_bind_native_measure()` uses that
probe to validate the same canonical graph as native init/decode and publish
workspace requirements only after success. Neither function invokes a reader,
provider lifecycle or allocator, and neither retains pointers. All control
records and immutable descriptor storage must be disjoint from mutable storage.

A caller allocates the probe, measures, frees the probe, and allocates the exact
private workspace with the reported alignment. One-shot lifecycle/decode calls still
validate the graph; measurement alone is not cached admission. An immutable
`DataBindNativePlan` instead retains measured descriptor requirements and
checks runtime budgets without repeating descriptor admission. Compiled plans
retain execution requirements only: traversal/lifecycle workspace bytes are
zero, and the decode requirement is aligned root staging plus peak recursive
scratch. Unaligned bases are admitted by the actual checked arena layout.
MessagePlan compiles native root and field admission with its existing logical
depth and field-capacity policy, then executes those plans with the caller's
runtime budgets. Root initialization and rollback need no traversal workspace;
the caller provides a field-seen bitmap followed by checked field staging and
recursive scratch. The admitted root checks full destination/workspace/reader
ranges and descriptor depth/item bounds before lifecycle or reader dispatch.
Rollback uses the already-admitted root to restore reflected owners and state
overlay bytes even after a field fails. Provider-backed object MessagePlan
uses the same compiled field decode and cumulative item/owned-byte accounting.
It admits logical root depth/node counts at compile time without requiring
native offsets for the root. Each temporary is cleaned on every exit; the
caller still discards the provider staging object on failure. BindingPlan
borrows native admission from its owned request/response/error MessagePlans;
ingress, client result and typed-error VALUE decode share the remaining-budget
execution path. Projected transport entries have no synthetic MAP root charge.
BindingPlan initialization also uses borrowed root/parameter admission and
rollback uses admitted restore-zero. No descriptor traversal workspace is
required by call lifecycle; cleanup errors are propagated. Canonical lifecycle
already restores overlay bytes, so no separate state-reset traversal is needed.
Allocation
failure remains OOM, and callers can complete all preparation before opening a
native cursor. Descriptor lifetime and immutability remain caller obligations.

## Actual resource use

Let `P` and `A` be descriptor-pointer size and alignment, `D` the native depth
limit, `R` the root native size, and `F` the maximum sum of `ceil(field_count / 8)`
over simultaneously active Struct frames. The decoder now uses actual one-bit
field tracking, including duplicate and missing-field detection.

- `traversal_bytes = lifecycle_bytes = D * P`.
- `staging_bytes = R`; `field_tracking_bytes = F`.
- `decode_bytes = align_up(R, A) + D * P + F`.
- `workspace_alignment = lcm(root_alignment, A)`.

Arithmetic is checked; the LCM does not assume power-of-two canonical alignment.
These capacities are exact for a suitably aligned base. To align an arbitrary
allocation, check `decode_bytes + workspace_alignment - 1`, align within it, and
retain the original pointer for freeing. An aligned probe needs `D * P`; the
bootstrap query includes `A - 1` extra bytes for an arbitrary probe address.

The requirements exclude provider heap capacity/headers, output storage and C
stack frames. Depth bounds recursive traversal. Static descriptor metadata bounds
its node set; native options also enforce an explicit total node budget. Unknown,
cyclic, overlapping, mismatched and unsupported graphs still fail validation.
Measurement cannot predict payload-dependent allocation success.

`container_depth` counts only Struct frames, zero for scalar/enum/buffer roots;
`descriptor_depth` includes scalar leaves. Native options, requirements and
diagnostics require the exact current record size and native ABI 2. Use the
matching headers and INIT macros; old ABI 1, shortened prefixes and extended
records are rejected before source I/O or provider callbacks. Diagnostics expose
`endpoint_status` for the reader or writer that failed. There is no old field
alias or compatibility execution path.

## Aggregate and per-value limits share one decoder

The original `data_bind_native_decode()` retains its aggregate
`options.max_owned_bytes` policy. The additive
`data_bind_native_decode_bounded(..., max_buffer_bytes, diagnostic)` uses exactly
the same graph validator, native decoder, publication and rollback path. It adds
a per-owned-value limit without weakening the aggregate bound. Before each
provider assignment the limit is `min(aggregate_remaining, max_buffer_bytes)`.
Zero permits empty payload only. Both limits count logical string/bytes payload,
not allocator headers or spare capacity. The sum cannot wrap.

Two three-byte values with aggregate six and per-value three succeed; a single
four-byte value fails even when aggregate capacity remains. An aggregate of five
still rejects two three-byte values. The tests exercise these separately,
including zero-length payload and late-field rollback to semantic zero.
D2a shares one admitted transaction between raw and compiled decode:
semantic-zero destination admission, temporary initialization, reader dispatch,
publication, rollback, cleanup and successful runtime usage accounting are
implemented once. The distinct raw/compiled workspace admission contracts
remain unchanged.

## ORM translation

TurboDB's row contract is preserved rather than mapped by similarly named fields:

| ORM limit | Translation |
| --- | --- |
| `scratch_bytes` | Actual simultaneously active field bitmaps; compare with measured `field_tracking_bytes`. Private traversal/staging is measured and allocated separately, not charged as caller scratch. |
| `max_depth` | Container-only bound. Check addition of one for native leaf-inclusive depth and independently reject measured `container_depth` over the original bound, including empty Struct nesting. |
| `max_container_items` | Per dynamic collection. The supported native-v1 graph has no dynamic collections; static Struct fields are not collection elements. Unsupported collection/optional kinds are rejected rather than silently admitted. |
| `max_buffer_bytes` | Pass unchanged to the bounded decoder as a per-value logical payload limit. Aggregate accounting remains overflow-safe at the address-space ceiling. |

For the supported static graph, ORM measures the canonical node count and uses
that exact count as its runtime total-node limit. It does not multiply the caller's
collection limit or expand its meaning. A two-field scalar row with scratch one,
depth one and collection limit zero is therefore valid, while scratch zero is not.

ORM uses a private prepare/publish pair. Preparation validates and allocates before
backend `open_cursor`, shape configuration or `next`; publish configures and moves
the cursor only on success. Failures leave unconsumed preparation/cursor owned by
the caller. The existing connection reservation and query/transaction holds cover
native creation and cleanup; the binder creates no lock, queue or owner registry.

## Validation boundaries

Existing canonical graph, lifecycle and enum behavior remains tested. Measurement
boundary assertions reflect the smaller *actual* bitmap storage, not inflated
capacity. New per-value/aggregate C cases and the existing C++17 consumer exercise
the shared bounded decoder. ORM retains original budgets and behavioral assertions;
only fixture reflection entries that lacked canonical `size_t`/`tstr` identities
are bound to the actual canonical metadata during setup.

Local source-level sanitizer results do not replace installed-package or complete
Windows/Linux acceptance. #58/#59/#60 remain subject to the original exact-head
consumer matrix, ownership/race/failure regressions, real PostgreSQL and unfiltered
root suite. Dynamic container/optional support is not added by this fix.


## Encode path

The standalone native encoder uses existing native measurement/admission before
the first writer token, with caller-provided traversal scratch. Native and
provider-backed MessagePlan encoders instead reuse their immutable field plans
and cached root requirements. Both execute the same canonical value encoder.
MessagePlan encoding needs no traversal or staging workspace; a NULL workspace
with zero bytes is valid. Source size/alignment, supplied workspace disjointness
and writer controls remain checked. Root descriptor admission applies before
output; actual VALUE item and owned-byte usage is cumulative across fields,
including the logical MAP root item. State-only ABSENT/NULL fields keep the
existing decode usage policy. Owned-byte accounting covers logical STRING/BYTES
payload, not provider allocation capacity.

The CSerde writer remains caller-owned and is left READY on successful encode;
the caller decides when outer framing is complete and when to call
`cserde_writer_finish()`. A failure may occur after earlier tokens were accepted;
MessagePlan does not provide transport output rollback.
