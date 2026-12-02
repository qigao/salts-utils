#ifndef DATA_BIND_NATIVE_INTERNAL_H
#define DATA_BIND_NATIVE_INTERNAL_H

#include "data_bind_native.h"

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Read one already-admitted canonical native leaf into a borrowed CSerde token.
 *
 * This helper performs no descriptor-graph traversal or schema/reflection
 * lookup. Callers must admit the descriptor at compile/preflight time.
 */
DataBindStatus data_bind_native_leaf_token(
    const cmeta_data_desc *data, const void *source, cserde_token *out);

/*
 * Restore storage admitted by an immutable binding/message plan. CMeta owns
 * reflected lifecycle; DataBind also zeros unreflected struct overlay bytes.
 * No descriptor admission, workspace, allocation or resolver lookup occurs.
 */
DataBindStatus data_bind_native_restore_zero_admitted(
    const cmeta_data_desc *data, void *storage);


/* Initialize an already-admitted composed decode root after checking the
 * runtime budgets and all mutable destination/workspace/reader ranges.
 * Root lifecycle needs no descriptor traversal or staging allocation. */
DataBindStatus data_bind_native_plan_init_decode(
    const DataBindNativePlan *plan, const DataBindNativeOptions *options,
    cserde_reader *reader, void *destination, size_t destination_bytes,
    DataBindNativeDiagnostic *diagnostic);

/* Actual runtime usage reported by one successful native decode or encode. */
typedef struct DataBindNativeUsage {
  size_t items;
  size_t owned_bytes;
} DataBindNativeUsage;

/* Decode an already-admitted field; usage is written only on success.
 * The caller owns the immutable plan and supplies remaining runtime budgets. */
DataBindStatus data_bind_native_plan_decode_usage(
    const DataBindNativePlan *plan, const DataBindNativeOptions *options,
    cserde_reader *reader, void *destination, size_t destination_bytes,
    DataBindNativeUsage *usage, DataBindNativeDiagnostic *diagnostic);

/* Check the admitted source and writer before output; no traversal scratch. */
DataBindStatus data_bind_native_plan_encode_preflight(
    const DataBindNativePlan *plan, const DataBindNativeOptions *options,
    const void *source, size_t source_bytes, cserde_writer *writer,
    DataBindNativeDiagnostic *diagnostic);

/* Encode an admitted value and report usage only on success. */
DataBindStatus data_bind_native_plan_encode_usage(
    const DataBindNativePlan *plan, const DataBindNativeOptions *options,
    const void *source, size_t source_bytes, cserde_writer *writer,
    DataBindNativeUsage *usage, DataBindNativeDiagnostic *diagnostic);

#ifdef __cplusplus
}
#endif

#endif /* DATA_BIND_NATIVE_INTERNAL_H */
