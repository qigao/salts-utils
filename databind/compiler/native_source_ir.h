#ifndef DATABIND_COMPILER_NATIVE_SOURCE_IR_H
#define DATABIND_COMPILER_NATIVE_SOURCE_IR_H

#include "idl_contract.h"
#include <stddef.h>
#include <stdio.h>

/* Compiler-private, deliberately narrow Contract-only Native lowering.
 * No Binary offsets, wire byte order or ownership assumptions.
 * Unsupported fields fail closed; caller owns no copied contract storage. */
/* Native ownership is independent of Binary layout. Keep ZERO/TRIVIAL as
 * the default so existing scalar fixture initializers remain valid.
 * No owning kind may enter the scalar-only renderer. */
typedef enum databind_native_source_ownership {
  DATABIND_NATIVE_TRIVIAL = 0,
  DATABIND_NATIVE_OWNED_TEXT,
  DATABIND_NATIVE_OWNED_BYTES,
  DATABIND_NATIVE_OWNED_RECORD,
  DATABIND_NATIVE_OWNED_SEQUENCE,
  DATABIND_NATIVE_OWNED_MAP,
  DATABIND_NATIVE_OWNED_SET,
  DATABIND_NATIVE_FIXED_BYTES,
  DATABIND_NATIVE_FIXED_ARRAY,
  DATABIND_NATIVE_FLAGS,
  DATABIND_NATIVE_UNION
} databind_native_source_ownership;

typedef struct databind_native_source_field {
  const char *name;
  const char *c_type;
  int optional;
  int nullable;
  databind_native_source_ownership ownership;
  /* Borrowed canonical logical element name for sequence fields. This is
   * metadata only: an owning CSTL element trait is required for rendering. */
  const char *element_type;
  int element_is_trivial;
  /* Canonical CMeta descriptor symbol for a scalar CSTL element. NULL
   * means provider admission is unresolved; never synthesize a descriptor. */
  const char *element_cmeta_symbol;
  const char *key_type;
  const char *value_type;
  const char *key_cmeta_symbol;
  const char *value_cmeta_symbol;
  /* Positive literal extent for DATABIND_NATIVE_FIXED_BYTES (bytes(N)) and
   * DATABIND_NATIVE_FIXED_ARRAY (T[N]). Zero for all other kinds. */
  size_t fixed_length;
} databind_native_source_field;

typedef struct databind_native_source_flag_item {
  const char *name;
  uint64_t bits;
} databind_native_source_flag_item;

typedef struct databind_native_source_flags {
  const char *name;
  size_t item_count;
  databind_native_source_flag_item *items;
} databind_native_source_flags;

typedef struct databind_native_source_union_case {
  const char *name;
  int64_t tag;
  const char *c_type;
  databind_native_source_ownership ownership;
  const char *cmeta_data_symbol;
} databind_native_source_union_case;

typedef struct databind_native_source_union {
  const char *name;
  size_t case_count;
  databind_native_source_union_case *cases;
} databind_native_source_union;

typedef struct databind_native_source_record {
  const char *name;
  size_t field_count;
  databind_native_source_field *fields;
} databind_native_source_record;

typedef struct databind_native_source_ir {
  size_t record_count;
  databind_native_source_record *records;
  /* Borrowed, immutable Contract namespace. A named Schema is mandatory
   * for stable cross-translation-unit CMeta type identity. */
  const char *schema_name;
  const char *schema_version; /* Optional Contract version, borrowed. */
  size_t flags_count;
  databind_native_source_flags *flags;
  size_t union_count;
  databind_native_source_union *unions;
} databind_native_source_ir;

typedef struct databind_native_source_diagnostic {
  char record_name[96];
  char field_name[96];
  char reason[192];
} databind_native_source_diagnostic;

int databind_native_source_ir_build(
    const IdlContract *contract, databind_native_source_ir *out);
int databind_native_source_ir_build_diagnosed(
    const IdlContract *contract,
    databind_native_source_ir *out,
    databind_native_source_diagnostic *diagnostic);
void databind_native_source_ir_destroy(databind_native_source_ir *ir);
/* Render a self-contained native C header for admitted scalar and owning
 * layouts. Presence/null-state flags are native representation only, not
 * Binary wire layout. Unsupported storage shapes fail before output opens. */
int databind_native_source_ir_write_header(
    const databind_native_source_ir *ir, const char *path);
int databind_native_source_ir_write_header_diagnosed(
    const databind_native_source_ir *ir,
    const char *path,
    databind_native_source_diagnostic *diagnostic);
/* Render after complete admission to a borrowed FILE*. The stream is never
 * closed or deleted; stdout is an allowed destination for source-only C. */
int databind_native_source_ir_write_stream(
    const databind_native_source_ir *ir, FILE *stream);
int databind_native_source_ir_write_stream_diagnosed(
    const databind_native_source_ir *ir,
    FILE *stream,
    databind_native_source_diagnostic *diagnostic);

#endif
