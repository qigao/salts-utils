#ifndef JINJA_CMETA_EXECUTOR_H
#define JINJA_CMETA_EXECUTOR_H

#include "jinja_cmeta_values.h"
#include "jinja_cmeta_text.h"
#include "jinja_cmeta_cells.h"
#include "jinja_cmeta_compare.h"
#include <unicode.h>

/* Private runtime state, shared by the executor's implementation units.
 * Exactly one owner exists per synchronous render. No public ABI. */
/* Render-owned iterator allocations. All aliases borrow fixed-address state.
 * Iterator handles retain their share of the cumulative value-slot quota. */
typedef struct JINJA_CMETA_ITERATOR_OWNER {
  JINJA_CMETA_ITERATOR_STATE *iterators;
  size_t iterator_count;
  JINJA_CMETA_BATCH *batches;
  size_t batch_count;
  JINJA_CMETA_SLICER *slicers;
  size_t slicer_count;
  struct JINJA_CMETA_TRANSFORM *transforms;
  size_t transform_count;
  unsigned iterator_depth;
} JINJA_CMETA_ITERATOR_OWNER;

typedef enum JINJA_CMETA_MODULE_STATE {
  JINJA_CMETA_MODULE_NONE,
  JINJA_CMETA_MODULE_INITIALIZING,
  JINJA_CMETA_MODULE_READY,
  JINJA_CMETA_MODULE_FAILED
} JINJA_CMETA_MODULE_STATE;

/* Loaded metadata remains alive until all render-local borrowers are gone. */
typedef struct JINJA_CMETA_TEMPLATE_INSTANCE {
  struct JINJA_CMETA_TEMPLATE_INSTANCE *next;
  const JINJA_CMETA_TEMPLATE *templ;
  JINJA_CMETA_CONTEXT root_context;
  JINJA_CMETA_ACTIVATION *root_activation;
  struct JINJA_CMETA_TEMPLATE_INSTANCE *parent;
  struct JINJA_CMETA_TEMPLATE_INSTANCE *chain_root;
  vstr module_body;
  JINJA_CMETA_VALUE module_value;
  JINJA_CMETA_MODULE_STATE module_state;
  int cacheable;
  int root_visible;
} JINJA_CMETA_TEMPLATE_INSTANCE;

typedef struct JINJA_CMETA_SCOPE {
  JINJA_CMETA_TEMPLATE_INSTANCE *instance;
  JINJA_CMETA_CONTEXT *template_context;
  size_t first_binding;
  size_t lexical_scope;
  size_t clear_scope;
  JINJA_CMETA_ACTIVATION *activation;
} JINJA_CMETA_SCOPE;

typedef struct JINJA_CMETA_REPR_FRAME {
  const struct JINJA_CMETA_REPR_FRAME *parent;
  const JINJA_CMETA_VALUE *value;
} JINJA_CMETA_REPR_FRAME;

/* One cursor per loop; source storage and metadata are borrowed for the render.
 * Retaining the cursor preserves CSTL generation checks and linear traversal. */
typedef struct JINJA_CMETA_COLLECTION_CURSOR {
  cmeta_data_collection_borrow_cursor borrow;
  size_t count;
  size_t index;
} JINJA_CMETA_COLLECTION_CURSOR;

/* One single-threaded owner for the complete render, including every include.
 * Fixed-address payloads and cumulative budgets survive instance switches. */
typedef struct JINJA_CMETA_RENDER_STATE {
  JINJA_CMETA_CONTEXT *contexts;
  size_t context_count;
  JINJA_CMETA_CELL_STORE cells;
  JINJA_CMETA_MEMORY *memory;
  JINJA_CMETA_CLOSURE *closures;
  size_t closure_count;
  size_t call_depth;
  size_t range_identity;
  size_t value_identity;
  JINJA_CMETA_LOOP_STATE *loop_states;
  vec_alloc_t *collection_cursors;
  unsigned max_render_depth;
  JINJA_CMETA_VALUE_SEMANTICS semantics;
  size_t active_expression_depth;
  JINJA_CMETA_VALUE *call_arguments;
  size_t call_argument_count;
  size_t *error_offset;
  const JINJA_CMETA_RENDERER *renderer;
  void *renderer_data;
  JINJA_CMETA_NODE *nodes;
  JINJA_CMETA_VALUE *changed_values;
  JINJA_CMETA_VALUE_STORE values;
  vstr *bindings;
  size_t namespace_count;
  JINJA_CMETA_HELPER *helpers;
  size_t helper_count;
  JINJA_CMETA_TEXT *capture_buffers;
  /* CMeta field lookup accepts canonical C names. Reuse one render-local
   * terminated adapter for Jinja's length-delimited identifiers and keys. */
  JINJA_CMETA_TEXT field_name;
  size_t capture_count;
  size_t capture_bytes;
  size_t collection_value_count;
  JINJA_CMETA_ITERATOR_OWNER iterator_owner;
  char *slice_bytes;
  size_t slice_byte_count;
  size_t pending_string_bytes;
  size_t node_count;
  size_t changed_value_count;
  size_t changed_value_capacity;
  JINJA_CMETA_STATUS status;
  JINJA_CMETA_TEMPLATE_INSTANCE *instances;
  size_t loaded_templates;
  size_t loaded_source_bytes;
  JINJA_CMETA_ERROR *error;
} JINJA_CMETA_RENDER_STATE;

typedef struct JINJA_CMETA_OUTPUT_GUARD {
  struct JINJA_CMETA_OUTPUT_GUARD *previous;
  size_t capture_depth;
  int suppress;
} JINJA_CMETA_OUTPUT_GUARD;

typedef struct JINJA_CMETA_PROVIDER {
  JINJA_CMETA_RENDER_STATE shared;
  const JINJA_CMETA_CLOSURE *active_block;
  JINJA_CMETA_OUTPUT_GUARD *output_guard;
  JINJA_CMETA_TEMPLATE_INSTANCE *instance;
  JINJA_CMETA_CONTEXT *context;
  JINJA_CMETA_ACTIVATION *activation;
  size_t lexical_scope;
  const JINJA_CMETA_FUNCTION *default_function;
  size_t default_parameter;
  JINJA_CMETA_CLOSURE *caller;
  size_t caller_expression;
  size_t binding_count;
  const JINJA_CMETA_REPR_FRAME *repr_frame;
  uint64_t random_state;
  JINJA_CMETA_SCOPE scopes[JINJA_CMETA_MAX_BLOCK_DEPTH];
  size_t scope_depth;
  size_t capture_stack[JINJA_CMETA_MAX_BLOCK_DEPTH];
  size_t capture_depth;
  JINJA_CMETA_VALUE capture_value;
  int capture_value_active;
  int autoescape;
  const JINJA_CMETA_INSTRUCTION *pending_control;
} JINJA_CMETA_PROVIDER;

typedef struct JINJA_CMETA_CALL_INPUT {
  JINJA_CMETA_VALUE *values;
  vstr keywords[JINJA_CMETA_MAX_COMPILED_EXPRESSIONS];
  size_t count;
  size_t positional;
  int expanded;
  int merge_expanded_keywords;
} JINJA_CMETA_CALL_INPUT;

/* Canonical executor services used by iterator execution. */
void *jinja_provider_allocate(JINJA_CMETA_PROVIDER *provider, size_t count, size_t width);

void *jinja_provider_zero(JINJA_CMETA_PROVIDER *provider, size_t count, size_t width);

size_t jinja_value_slot_limit(const JINJA_CMETA_PROVIDER *provider);

JINJA_CMETA_STATUS jinja_ensure_collection_storage(JINJA_CMETA_PROVIDER *provider,
                                                         size_t count);

JINJA_CMETA_STATUS jinja_value_identify(JINJA_CMETA_PROVIDER *provider, JINJA_CMETA_VALUE *value);

JINJA_CMETA_NODE *jinja_loop_advance(JINJA_CMETA_PROVIDER *provider,
                                          JINJA_CMETA_NODE *sequence);

JINJA_CMETA_STATUS jinja_loop_attribute(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *sequence, vstr name, JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_filtered_cache_until(JINJA_CMETA_PROVIDER *provider,
                                                    JINJA_CMETA_NODE *node, size_t index);

JINJA_CMETA_STATUS jinja_lookup_item(JINJA_CMETA_PROVIDER *provider,
                                            const JINJA_CMETA_VALUE *base,
                                            const JINJA_CMETA_VALUE *key, size_t depth,
                                            JINJA_CMETA_VALUE *result);

int jinja_string_bytes_fit(const JINJA_CMETA_PROVIDER *provider, size_t size);

JINJA_CMETA_STATUS jinja_value_truthy(JINJA_CMETA_PROVIDER *provider,
                                             const JINJA_CMETA_VALUE *value, int *result);






/* Shared render services used by builtin execution. */
JINJA_CMETA_STATUS jinja_dump_value_repr(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *value, size_t depth,
    int (*out_fn)(const char *, size_t, void *), void *renderer_data);

JINJA_CMETA_STATUS jinja_lookup_struct_item(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_BORROWED_VIEW base, vstr name, JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_invoke_host_function(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_CALLABLE *callable, const JINJA_CMETA_CALL_INPUT *input,
    const JINJA_CMETA_VALUE *leading, JINJA_CMETA_VALUE *value);

JINJA_CMETA_STATUS jinja_build_mapping(JINJA_CMETA_PROVIDER *provider,
    const vstr *keywords, size_t count,
    JINJA_CMETA_EXPRESSION_KIND kind, size_t positional,
    JINJA_CMETA_VALUE *value, JINJA_CMETA_VALUE *arguments);

void jinja_provider_fail(JINJA_CMETA_PROVIDER *provider, JINJA_CMETA_STATUS status);

#endif
