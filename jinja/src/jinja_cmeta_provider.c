#include "jinja_cmeta_internal.h"

#include <time.h>
#include "jinja_cmeta_runtime_internal.h"
#include "jinja_cmeta_values.h"
#include "jinja_cmeta_text.h"
#include "jinja_cmeta_value.h"
#include "jinja_cmeta_scalar.h"
#include "jinja_cmeta_borrow.h"
#include "jinja_cmeta_value_ops.h"
#include "jinja_cmeta_compare.h"
#include "jinja_cmeta_iterator.h"
#include "jinja_cmeta_builtin.h"
#include "jinja_cmeta_cells.h"
#include "jinja_cmeta_environment.h"
#include "jinja_float.h"
#include "parser/jinja_text_lexer.h"

#include <cmeta/core_data.h>
#include <cmeta/object_scope.h>
#include <cmeta/scope.h>
#include <unicode.h>
#include <core/tstr.h>

#include <errno.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>


enum { JINJA_CMETA_CONTEXT_ENTRY_WIDTH = 2u };

typedef struct JINJA_CMETA_RECURSIVE_INPUT {
  const JINJA_CMETA_VALUE *value;
  const JINJA_CMETA_LOOP_STATE *caller;
} JINJA_CMETA_RECURSIVE_INPUT;

typedef struct JINJA_CMETA_BINDING {
  vstr name;
  JINJA_CMETA_VALUE value;
  const JINJA_CMETA_INSTRUCTION *attribute;
} JINJA_CMETA_BINDING;

void *jinja_provider_allocate(JINJA_CMETA_PROVIDER *provider, size_t count, size_t width) {
  void *data = NULL;
  const JINJA_CMETA_STATUS status = jinja_cmeta_memory_new(provider->shared.memory, count, width, &data);
  if (status != JINJA_CMETA_OK) provider->shared.status = status;
  return data;
}

void *jinja_provider_zero(JINJA_CMETA_PROVIDER *provider, size_t count, size_t width) {
  void *data = jinja_provider_allocate(provider, count, width);
  if (data != NULL) memset(data, 0, count * width);
  return data;
}

/* Preserve the cumulative max_values quota without allocating a VALUE
 * slot for each retained iterator execution owner. */
size_t jinja_value_slot_limit(const JINJA_CMETA_PROVIDER *provider) {
  return provider->shared.values.limit - provider->shared.iterator_owner.iterator_count;
}

static void jinja_record_render_error(JINJA_CMETA_PROVIDER *provider, JINJA_CMETA_STATUS status) {
  JINJA_CMETA_ERROR *error = provider->shared.error;
  if (status == JINJA_CMETA_OK || error->status != JINJA_CMETA_OK) return;
  jinja_cmeta_error_set(error, status, *provider->shared.error_offset,
      status == JINJA_CMETA_ERR_CAPACITY && provider->shared.semantics.value_limit_error != NULL
          ? provider->shared.semantics.value_limit_error
      : status == JINJA_CMETA_ERR_CAPACITY ? "render workspace or value limit exceeded"
      : status == JINJA_CMETA_ERR_LOADER ? "include requires a template environment and loader"
      : "template rendering failed");
  jinja_cmeta_error_name(error, provider->instance->templ->name);
}

static const char jinja_template_reference_repr[] = "<TemplateReference None>";

static JINJA_CMETA_STATUS jinja_block_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_TEMPLATE_INSTANCE *start, vstr name,
    JINJA_CMETA_CONTEXT *context, JINJA_CMETA_VALUE *value);
static JINJA_CMETA_STATUS jinja_super_value(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_CLOSURE *block, JINJA_CMETA_VALUE *value);
static JINJA_CMETA_STATUS jinja_module_export(JINJA_CMETA_TEMPLATE_INSTANCE *instance,
    vstr name, JINJA_CMETA_VALUE *value);

static int jinja_output_suppressed(const JINJA_CMETA_PROVIDER *provider) {
  for (const JINJA_CMETA_OUTPUT_GUARD *guard = provider->output_guard;
       guard != NULL; guard = guard->previous)
    if (guard->suppress && guard->capture_depth == provider->capture_depth) return 1;
  return 0;
}

static JINJA_CMETA_STATUS jinja_scope_initialize(JINJA_CMETA_PROVIDER *provider,
    size_t scope, JINJA_CMETA_ACTIVATION *parent);
static JINJA_CMETA_STATUS jinja_function_value(JINJA_CMETA_PROVIDER *provider,
    size_t function, JINJA_CMETA_VALUE *value);
static JINJA_CMETA_STATUS jinja_scope_at(JINJA_CMETA_PROVIDER *provider,
    size_t pc, JINJA_CMETA_SCOPE_PART part, JINJA_CMETA_ACTIVATION *parent);

static const JINJA_CMETA_CELL_BINDING *jinja_lexical_binding(
    const JINJA_CMETA_PROVIDER *provider, vstr name, int local) {
  size_t scope = provider->lexical_scope;
  while (scope != SIZE_MAX) {
    const JINJA_CMETA_LEXICAL_SCOPE *frame = &provider->instance->templ->lexical_scopes[scope];
    for (size_t i = 0u; i < frame->binding_count; ++i) {
      const JINJA_CMETA_CELL_BINDING *binding = &provider->instance->templ->cell_bindings[frame->first_binding + i];
      vstr candidate = provider->instance->templ->cells[binding->cell].name;
      if (candidate.len == name.len && memcmp(candidate.data, name.data, name.len) == 0) return binding;
    }
    if (local) break;
    scope = frame->parent;
  }
  return NULL;
}

/* Cells are the sole value owners. The render-owned name ledger only accounts
 * active writes against max_nodes; scope exit restores its count, not payloads.
 * Ledger admission is O(active bindings * name length), without reallocations. */
static int jinja_parameter_needs_missing_guard(const JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_CELL_BINDING *binding) {
  if (binding->load != JINJA_CMETA_CELL_ARGUMENT) return 1;
  const JINJA_CMETA_FUNCTION *function = provider->default_function;
  const JINJA_CMETA_CELL *cell = &provider->instance->templ->cells[binding->cell];
  if (function == NULL || cell->owner != function->scope) return 0;
  for (size_t i = provider->default_parameter; i < function->parameter_count; ++i) {
    const JINJA_CMETA_PARAMETER *parameter = &provider->instance->templ->parameters[function->first_parameter + i];
    if (cell->name.len == parameter->name_length &&
        memcmp(cell->name.data, provider->instance->templ->program_strings + parameter->name_offset,
               parameter->name_length) == 0) return 1;
  }
  return 0;
}

static const JINJA_CMETA_VALUE *jinja_binding_find(JINJA_CMETA_PROVIDER *provider, vstr name) {
  static const JINJA_CMETA_VALUE missing = {.kind = JINJA_CMETA_VALUE_MISSING};
  static const JINJA_CMETA_VALUE undefined = {.kind = JINJA_CMETA_VALUE_UNDEFINED};
  if (provider->activation != NULL) {
    const JINJA_CMETA_CELL_BINDING *binding = jinja_lexical_binding(provider, name, 0);
    JINJA_CMETA_CELL_VALUE *cell;
    if (binding == NULL) return NULL;
    JINJA_CMETA_STATUS status = jinja_cmeta_activation_cell(provider->activation, binding->cell, &cell);
    if (status != JINJA_CMETA_OK) {
      provider->shared.status = status;
      return NULL;
    }
    if (!cell->bound || cell->value.kind == JINJA_CMETA_VALUE_MISSING)
      return jinja_parameter_needs_missing_guard(provider, binding) ? &undefined : &missing;
    return &cell->value;
  }
  return NULL;
}

static JINJA_CMETA_STATUS jinja_binding_write(JINJA_CMETA_PROVIDER *provider, vstr name,
                                               const JINJA_CMETA_VALUE *value) {
  JINJA_CMETA_CELL_VALUE *cell;
  if (provider->activation == NULL) return JINJA_CMETA_ERR_METADATA;
  {
    const JINJA_CMETA_CELL_BINDING *binding = jinja_lexical_binding(provider, name, 1);
    if (binding == NULL) return JINJA_CMETA_ERR_METADATA;
    JINJA_CMETA_STATUS status = jinja_cmeta_activation_cell(provider->activation, binding->cell, &cell);
    if (status != JINJA_CMETA_OK) return status;
  }
  size_t first = provider->scope_depth == 0u ? 0u : provider->scopes[provider->scope_depth - 1u].first_binding;
  size_t i = provider->binding_count;
  while (i > first) {
    vstr binding = provider->shared.bindings[--i];
    if (binding.len == name.len && memcmp(binding.data, name.data, name.len) == 0) {
      *cell = (JINJA_CMETA_CELL_VALUE){.bound = 1, .assigned = 1,
        .exported = provider->lexical_scope == 0u && name.len != 0u && name.data[0] != '_',
        .value = *value};
      return JINJA_CMETA_OK;
    }
  }
  if (provider->binding_count == provider->shared.semantics.node_capacity) return JINJA_CMETA_ERR_CAPACITY;
  if (provider->shared.bindings == NULL) {
    provider->shared.bindings = (vstr *)jinja_provider_zero(provider, provider->shared.semantics.node_capacity,
                                                        sizeof(*provider->shared.bindings));
    if (provider->shared.bindings == NULL) return provider->shared.status;
  }
  /* Active entries account for writes, while cells remain the sole value owner. */
  provider->shared.bindings[provider->binding_count++] = name;
  *cell = (JINJA_CMETA_CELL_VALUE){.bound = 1, .assigned = 1,
        .exported = provider->lexical_scope == 0u && name.len != 0u && name.data[0] != '_',
        .value = *value};
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_scope_enter(JINJA_CMETA_PROVIDER *provider) {
  if (provider->scope_depth == JINJA_CMETA_MAX_BLOCK_DEPTH) return JINJA_CMETA_ERR_CAPACITY;
  provider->scopes[provider->scope_depth] =
      (JINJA_CMETA_SCOPE){.first_binding = provider->binding_count,
          .lexical_scope = provider->lexical_scope, .clear_scope = SIZE_MAX, .activation = provider->activation,
          .instance = provider->instance, .template_context = provider->context};
  ++provider->scope_depth;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_scope_leave(JINJA_CMETA_PROVIDER *provider) {
  if (provider->scope_depth == 0u) return JINJA_CMETA_ERR_RENDER;
  JINJA_CMETA_SCOPE *scope = &provider->scopes[provider->scope_depth - 1u];
  if (scope->clear_scope != SIZE_MAX) {
    JINJA_CMETA_STATUS status = jinja_cmeta_activation_clear(provider->activation, scope->clear_scope);
    if (status != JINJA_CMETA_OK) return status;
  }
  provider->activation = scope->activation;
  provider->instance = scope->instance;
  provider->context = scope->template_context;
  provider->lexical_scope = scope->lexical_scope;
  provider->binding_count = provider->scopes[--provider->scope_depth].first_binding;
  return JINJA_CMETA_OK;
}


static int jinja_borrowed_truthy(JINJA_CMETA_PROVIDER *provider, JINJA_CMETA_BORROWED_VIEW node);
static JINJA_CMETA_STATUS jinja_expression_value(JINJA_CMETA_PROVIDER *provider,
                                                 JINJA_CMETA_NODE *context, size_t index,
                                                 size_t depth, JINJA_CMETA_VALUE *value);
static JINJA_CMETA_NODE *jinja_iteration_child_at(JINJA_CMETA_NODE *node, unsigned index,
                                                 JINJA_CMETA_PROVIDER *provider);
static JINJA_CMETA_STATUS jinja_resolve_value_path(JINJA_CMETA_PROVIDER *provider,
                                                   JINJA_CMETA_NODE *context, vstr path,
                                                   JINJA_CMETA_VALUE *value);

static const cmeta_type_identity jinja_cmeta_integer_identity =
    CMETA_TYPE_ID_ATOM_INIT("salts-utils.jinja-cmeta.IntegerLiteral.v1");
static const cmeta_type_desc jinja_cmeta_integer_type = {"int64_t",
                                                         sizeof(int64_t),
                                                         _Alignof(int64_t),
                                                         CMETA_T_INTEGER,
                                                         NULL,
                                                         NULL,
                                                         &jinja_cmeta_integer_identity};
static const cmeta_data_integer_shape jinja_cmeta_integer_shape = {
    (uint8_t)(sizeof(int64_t) * CHAR_BIT)};
static const cmeta_data_desc jinja_cmeta_integer_desc = {
    sizeof(cmeta_data_desc),
    CMETA_DATA_DESC_ABI_VERSION,
    "salts-utils.jinja-cmeta.IntegerLiteral.data.v1",
    "Jinja integer literal",
    CMETA_DATA_SINT,
    &jinja_cmeta_integer_type,
    &jinja_cmeta_integer_shape,
    NULL,
    NULL,
    NULL};

static const cmeta_data_buffer_shape jinja_cmeta_vstr_shape = {CMETA_DATA_BUFFER_BORROWED};
static const cmeta_data_desc jinja_cmeta_vstr_desc = {sizeof(cmeta_data_desc),
                                                      CMETA_DATA_DESC_ABI_VERSION,
                                                      "salts.vstr.data.v1",
                                                      "vstr",
                                                      CMETA_DATA_STRING,
                                                      &cmeta_vstr_cmeta_type,
                                                      &jinja_cmeta_vstr_shape,
                                                      &cmeta_vstr_cmeta_buffer_ops,
                                                      NULL,
                                                      NULL};


const cmeta_data_desc *jinja_cmeta_vstr_data(void) { return &jinja_cmeta_vstr_desc; }

void jinja_provider_fail(JINJA_CMETA_PROVIDER *provider, JINJA_CMETA_STATUS status) {
  if (provider->shared.status == JINJA_CMETA_OK) provider->shared.status = status;
}

static JINJA_CMETA_NODE *jinja_provider_reserve(JINJA_CMETA_PROVIDER *provider) {
  if (provider->shared.node_count == provider->shared.semantics.node_capacity) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_CAPACITY);
    return NULL;
  }
  return &provider->shared.nodes[provider->shared.node_count++];
}

static JINJA_CMETA_NODE *jinja_provider_node(JINJA_CMETA_PROVIDER *provider, const void *object,
                                             const cmeta_data_desc *desc,
                                             JINJA_CMETA_NODE *parent) {
  JINJA_CMETA_NODE *node;
  if (object == NULL || !cmeta_data_desc_valid(desc)) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
    return NULL;
  }
  node = jinja_provider_reserve(provider);
  if (node == NULL) return NULL;
  node->object = object;
  node->desc = desc;
  node->parent = parent;
  node->expression_kind = 0;
  return node;
}

static JINJA_CMETA_NODE *jinja_provider_bool_node(JINJA_CMETA_PROVIDER *provider, bool value,
                                                  JINJA_CMETA_NODE *parent) {
  JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
  if (node == NULL) return NULL;
  node->owned_bool = value;
  node->object = &node->owned_bool;
  node->desc = &cmeta_data_bool;
  node->parent = parent;
  node->expression_kind = JINJA_CMETA_EXPRESSION_BOOL;
  return node;
}

static JINJA_CMETA_NODE *jinja_provider_integer_node(JINJA_CMETA_PROVIDER *provider, int64_t value,
                                                     JINJA_CMETA_NODE *parent) {
  JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
  if (node == NULL) return NULL;
  node->owned_integer = value;
  node->object = &node->owned_integer;
  node->desc = &jinja_cmeta_integer_desc;
  node->parent = parent;
  node->expression_kind = JINJA_CMETA_EXPRESSION_INTEGER;
  return node;
}

static JINJA_CMETA_NODE *jinja_provider_float_node(JINJA_CMETA_PROVIDER *provider, double value,
                                                   JINJA_CMETA_NODE *parent) {
  JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
  if (node == NULL) return NULL;
  node->owned_float = value;
  node->object = &node->owned_float;
  node->desc = &cmeta_data_double;
  node->parent = parent;
  node->expression_kind = JINJA_CMETA_EXPRESSION_FLOAT;
  return node;
}

static JINJA_CMETA_NODE *jinja_provider_string_node(JINJA_CMETA_PROVIDER *provider, vstr value,
                                                    JINJA_CMETA_NODE *parent) {
  JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
  if (node == NULL) return NULL;
  node->owned_string = value;
  node->object = &node->owned_string;
  node->desc = &jinja_cmeta_vstr_desc;
  node->parent = parent;
  node->expression_kind = JINJA_CMETA_EXPRESSION_STRING;
  return node;
}

static JINJA_CMETA_NODE *jinja_provider_collection_node(JINJA_CMETA_PROVIDER *provider,
                                                        const JINJA_CMETA_VALUE *value,
                                                        JINJA_CMETA_NODE *parent) {
  JINJA_CMETA_NODE *node;
  size_t visible_count;
  JINJA_CMETA_STATUS status;
  if (provider == NULL || value == NULL || !jinja_value_is_container(value->kind)) {
    if (provider != NULL) jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
    return NULL;
  }
  visible_count = value->collection_item_count;
  if (value->kind == JINJA_CMETA_VALUE_DICT) {
    status = jinja_dict_unique_count(&provider->shared.semantics, value, 0u, &visible_count);
    if (status != JINJA_CMETA_OK) {
      jinja_provider_fail(provider, status);
      return NULL;
    }
  }
  node = jinja_provider_reserve(provider);
  if (node == NULL) return NULL;
  node->owned_sequence = (cmeta_data_collection_view){NULL, visible_count, 0u, NULL};
  node->object = &node->owned_sequence;
  node->desc = &cmeta_data_sequence;
  node->parent = parent;
  node->collection_item_count = value->collection_item_count;
  node->collection_values = value->collection_values;
  node->expression_kind = value->kind == JINJA_CMETA_VALUE_LIST    ? JINJA_CMETA_EXPRESSION_LIST
                          : value->kind == JINJA_CMETA_VALUE_TUPLE ? JINJA_CMETA_EXPRESSION_TUPLE
                                                                   : JINJA_CMETA_EXPRESSION_DICT;
  return node;
}


static JINJA_CMETA_NODE *jinja_provider_iteration_child(JINJA_CMETA_NODE *child, size_t index,
                                                        size_t length, JINJA_CMETA_NODE *sequence) {
  if (child == NULL || sequence == NULL) return NULL;
  if (index >= length) return NULL;
  child->loop_index = index;
  child->loop_length = length;
  child->loop_sequence = sequence;
  child->loop_alias = sequence->loop_alias;
  child->has_loop_info = 1;
  return child;
}


static void *jinja_provider_value_node(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *value, JINJA_CMETA_NODE *context);


static JINJA_CMETA_NODE *jinja_nearest_loop_node(JINJA_CMETA_NODE *context) {
  JINJA_CMETA_NODE *candidate;
  for (candidate = context; candidate != NULL; candidate = candidate->parent)
    if (candidate->has_loop_info && !candidate->is_loop_object) return candidate;
  return NULL;
}

static JINJA_CMETA_NODE *jinja_find_loop_alias(JINJA_CMETA_NODE *context,
                                              const char *name, size_t size) {
  JINJA_CMETA_NODE *candidate;
  for (candidate = context; candidate != NULL; candidate = candidate->parent) {
    if (candidate->has_loop_info && !candidate->is_loop_object &&
        candidate->loop_alias.len == size && size != 0u &&
        memcmp(candidate->loop_alias.data, name, size) == 0)
      return candidate;
  }
  return NULL;
}

/* The physical cursor also counts missing values discarded by lookahead.
 * Retained nodes have stable addresses until the single render is destroyed. */
static JINJA_CMETA_NODE *jinja_loop_fetch(JINJA_CMETA_PROVIDER *provider,
                                        JINJA_CMETA_NODE *sequence) {
  if (sequence->loop_next_index > UINT_MAX || sequence->loop_next_index == SIZE_MAX) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_CAPACITY);
    return NULL;
  }
  JINJA_CMETA_NODE *child = jinja_iteration_child_at(sequence,
      (unsigned)sequence->loop_next_index, provider);
  if (child != NULL) ++sequence->loop_next_index;
  return child;
}

static JINJA_CMETA_NODE *jinja_loop_peek_node(JINJA_CMETA_PROVIDER *provider,
                                            JINJA_CMETA_NODE *sequence) {
  if (sequence->loop_peek == NULL) {
    JINJA_CMETA_NODE *child = jinja_loop_fetch(provider, sequence);
    /* Jinja's missing singleton is also its empty lookahead marker. */
    if (child != NULL && !child->is_missing) sequence->loop_peek = child;
  }
  return sequence->loop_peek;
}

JINJA_CMETA_NODE *jinja_loop_advance(JINJA_CMETA_PROVIDER *provider,
                                          JINJA_CMETA_NODE *sequence) {
  size_t index = 0u;
  if (sequence->loop_current != NULL) {
    if (sequence->loop_current->loop_index >= UINT_MAX) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_CAPACITY);
      return NULL;
    }
    index = sequence->loop_current->loop_index + 1u;
  }
  JINJA_CMETA_NODE *child = sequence->loop_peek;
  if (child == NULL) child = jinja_loop_fetch(provider, sequence);
  if (child != NULL) {
    sequence->loop_peek = NULL;
    child->loop_index = index;
    sequence->loop_previous = sequence->loop_current;
    sequence->loop_current = child;
  }
  return child;
}

static JINJA_CMETA_NODE *jinja_loop_neighbor_node(JINJA_CMETA_PROVIDER *provider,
                                                  const JINJA_CMETA_NODE *loop, int previous) {
  JINJA_CMETA_NODE *neighbor;
  JINJA_CMETA_NODE *source;

  if (provider == NULL || loop == NULL || !loop->has_loop_info || loop->loop_sequence == NULL ||
      loop->loop_length == 0u || loop->loop_index >= loop->loop_length) {
    if (provider != NULL) jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
    return NULL;
  }
  if (previous) {
    if (loop->loop_index == 0u) return NULL;
    source = loop->loop_sequence->loop_previous;
  } else {
    source = jinja_loop_peek_node(provider, loop->loop_sequence);
  }
  if (source == NULL) return NULL;
  neighbor = jinja_provider_reserve(provider);
  if (neighbor == NULL) return NULL;
  *neighbor = *source;
  neighbor->parent = loop->parent;
  neighbor->loop_index = 0u;
  neighbor->loop_length = 0u;
  neighbor->loop_sequence = NULL;
  neighbor->has_loop_info = 0;
  return neighbor;
}

static JINJA_CMETA_STATUS jinja_loop_length(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_NODE *loop, size_t *length) {
  JINJA_CMETA_NODE *receiver = loop != NULL ? loop->loop_sequence : NULL;
  /* len(LoopContext) is the full source length, not its remaining count.
   * Follow sized receivers without consuming them; only unsized sources drain. */
  for (size_t depth = 0u; depth < provider->shared.semantics.node_capacity; ++depth) {
    if (loop == NULL || loop->loop_sequence == NULL) return JINJA_CMETA_ERR_RENDER;
    JINJA_CMETA_NODE *sequence = loop->loop_sequence;
    if (sequence->loop_length_known) {
      *length = sequence->loop_reported_length;
      receiver->loop_reported_length = *length;
      receiver->loop_length_known = 1;
      return JINJA_CMETA_OK;
    }
    int filtered = sequence->loop_state != NULL && sequence->loop_state->source != NULL;
    if (!filtered && sequence->iterator != NULL &&
        sequence->iterator->kind == JINJA_CMETA_ITERATOR_LOOP) {
      if (sequence->iterator->loop == NULL) return JINJA_CMETA_ERR_RENDER;
      loop = sequence->iterator->loop->loop_current;
      continue;
    }
    if (filtered || sequence->expression_kind == JINJA_CMETA_EXPRESSION_ITEMS) {
      JINJA_CMETA_STATUS status = jinja_iterator_cache_until(provider, sequence, SIZE_MAX);
      if (status != JINJA_CMETA_OK) return status;
      size_t produced = sequence->loop_current != NULL ? sequence->loop_current->loop_index + 1u : 0u;
      size_t peek = sequence->loop_peek != NULL ? 1u : 0u;
      if (produced > sequence->loop_next_index ||
          peek > sequence->loop_next_index - produced) return JINJA_CMETA_ERR_RENDER;
      size_t discarded = sequence->loop_next_index - produced - peek;
      if (discarded > sequence->iterator_cached_count) return JINJA_CMETA_ERR_RENDER;
      *length = sequence->iterator_cached_count - discarded;
    } else *length = loop->loop_length;
    sequence->loop_reported_length = *length;
    sequence->loop_length_known = 1;
    receiver->loop_reported_length = *length;
    receiver->loop_length_known = 1;
    return JINJA_CMETA_OK;
  }
  return JINJA_CMETA_ERR_CAPACITY;
}

static int jinja_loop_property_node(JINJA_CMETA_PROVIDER *provider,
                                    const JINJA_CMETA_NODE *loop, const char *name, size_t size,
                                    JINJA_CMETA_NODE *result) {
  int boolean = 0;
  int is_boolean = 0;
  size_t integer = 0u;
  size_t length = loop != NULL ? loop->loop_length : 0u;

  if (loop != NULL && loop->loop_sequence != NULL) {
    int needs_length = jinja_name_equal(name, size, "length") ||
                       jinja_name_equal(name, size, "revindex") ||
                       jinja_name_equal(name, size, "revindex0");
    if (needs_length) {
      JINJA_CMETA_STATUS status = jinja_loop_length(provider, loop, &length);
      if (status != JINJA_CMETA_OK) {
        jinja_provider_fail(provider, status);
        return 0;
      }
    }
  }

  if (loop == NULL || result == NULL || !loop->has_loop_info || loop->loop_length == 0u ||
      loop->loop_index >= loop->loop_length)
    return 0;
  if (jinja_name_equal(name, size, "index0")) integer = loop->loop_index;
  else if (jinja_name_equal(name, size, "index")) integer = loop->loop_index + 1u;
  else if (jinja_name_equal(name, size, "revindex0"))
    integer = length - loop->loop_index - 1u;
  else if (jinja_name_equal(name, size, "revindex")) integer = length - loop->loop_index;
  else if (jinja_name_equal(name, size, "length")) integer = length;
  else if (jinja_name_equal(name, size, "depth0") || jinja_name_equal(name, size, "depth")) {
    integer = loop->loop_sequence != NULL && loop->loop_sequence->loop_state != NULL
        ? loop->loop_sequence->loop_state->recursive_depth : 0u;
    if (jinja_name_equal(name, size, "depth")) ++integer;
  }
  else if (jinja_name_equal(name, size, "first")) {
    boolean = loop->loop_index == 0u;
    is_boolean = 1;
  } else if (jinja_name_equal(name, size, "last")) {
    boolean = jinja_loop_peek_node(provider, loop->loop_sequence) == NULL;
    if (provider->shared.status != JINJA_CMETA_OK) return 0;
    is_boolean = 1;
  } else {
    return 0;
  }
  *result = (JINJA_CMETA_NODE){0};
  result->parent = (JINJA_CMETA_NODE *)loop;
  if (is_boolean) {
    result->owned_bool = boolean != 0;
    result->object = &result->owned_bool;
    result->desc = &cmeta_data_bool;
    result->expression_kind = JINJA_CMETA_EXPRESSION_BOOL;
  } else {
    if (integer > (size_t)INT64_MAX) return 0;
    result->owned_integer = (int64_t)integer;
    result->object = &result->owned_integer;
    result->desc = &jinja_cmeta_integer_desc;
    result->expression_kind = JINJA_CMETA_EXPRESSION_INTEGER;
  }
  return 1;
}


JINJA_CMETA_STATUS jinja_loop_attribute(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *sequence, vstr name, JINJA_CMETA_VALUE *result) {
  if (sequence == NULL || sequence->loop_current == NULL) return JINJA_CMETA_ERR_RENDER;
  const JINJA_CMETA_NODE *loop = sequence->loop_current;
  *result = (JINJA_CMETA_VALUE){0};
  if (vstr_eq(name, vstr_from_cstr("cycle")) || vstr_eq(name, vstr_from_cstr("changed"))) {
    *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_CALLABLE, .callable = {.loop = sequence,
        .kind = vstr_eq(name, vstr_from_cstr("cycle"))
            ? JINJA_CMETA_EXPRESSION_LOOP_CYCLE : JINJA_CMETA_EXPRESSION_LOOP_CHANGED}};
    return JINJA_CMETA_OK;
  }
  if (vstr_eq(name, vstr_from_cstr("previtem")) || vstr_eq(name, vstr_from_cstr("nextitem"))) {
    JINJA_CMETA_NODE *neighbor = jinja_loop_neighbor_node(provider, loop,
        vstr_eq(name, vstr_from_cstr("previtem")));
    if (neighbor != NULL) *result = jinja_value_from_node(neighbor);
    return provider->shared.status;
  }
  JINJA_CMETA_NODE property;
  if (jinja_loop_property_node(provider, loop, name.data, name.len, &property)) {
    if (property.expression_kind == JINJA_CMETA_EXPRESSION_BOOL)
      *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_BOOL, .boolean = property.owned_bool};
    else
      *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_INTEGER, .integer = property.owned_integer};
  }
  return provider->shared.status;
}

/* Jinja names are borrowed spans and may contain embedded NUL bytes. CMeta's
 * canonical Reflection surface uses non-empty C strings, so only this policy
 * adapter materializes a terminated name. Field resolution, offset admission,
 * and the borrowed read remain owned by CMeta. */
static JINJA_CMETA_STATUS jinja_resolve_path(JINJA_CMETA_PROVIDER *provider,
                                             JINJA_CMETA_NODE *context, vstr path,
                                             JINJA_CMETA_NODE *result, int *found) {
  JINJA_CMETA_NODE current = {0};
  size_t segment_start = 0u;
  int first = 1;

  if (provider == NULL || context == NULL || result == NULL || found == NULL ||
      !vstr_is_valid(path) || path.len == 0u)
    return JINJA_CMETA_ERR_RENDER;
  *found = 0;
  if (path.len == sizeof(JINJA_CMETA_CURRENT_LOOP_NAME) - 1u &&
      memcmp(path.data, JINJA_CMETA_CURRENT_LOOP_NAME,
             sizeof(JINJA_CMETA_CURRENT_LOOP_NAME) - 1u) == 0) {
    JINJA_CMETA_NODE *loop = jinja_nearest_loop_node(context);
    if (loop != NULL) {
      *result = *loop;
      *found = 1;
    }
    return JINJA_CMETA_OK;
  }
  if (path.len == 1u && path.data[0] == '.') {
    *result = *context;
    *found = 1;
    return JINJA_CMETA_OK;
  }
  if (path.len > 5u && memcmp(path.data, "loop.", 5u) == 0) {
    JINJA_CMETA_NODE *candidate;
    size_t property_end = 5u;
    for (candidate = context; candidate != NULL; candidate = candidate->parent) {
      if (!candidate->has_loop_info || candidate->is_loop_object) continue;
      while (property_end < path.len && path.data[property_end] != '.')
        ++property_end;
      if (jinja_name_equal(path.data + 5u, property_end - 5u, "previtem") ||
          jinja_name_equal(path.data + 5u, property_end - 5u, "nextitem")) {
        JINJA_CMETA_NODE *neighbor = jinja_loop_neighbor_node(
            provider, candidate, jinja_name_equal(path.data + 5u, property_end - 5u, "previtem"));
        if (neighbor == NULL) {
          if (provider->shared.status != JINJA_CMETA_OK) return provider->shared.status;
          return property_end == path.len ? JINJA_CMETA_OK : JINJA_CMETA_ERR_RENDER;
        }
        current = *neighbor;
      } else if (!jinja_loop_property_node(provider, candidate, path.data + 5u, property_end - 5u,
                                           &current)) {
        return provider->shared.status;
      }
      if (property_end == path.len) {
        *result = current;
        *found = 1;
        return JINJA_CMETA_OK;
      }
      segment_start = property_end + 1u;
      first = 0;
      break;
    }
  }

  while (segment_start < path.len) {
    const cmeta_data_desc *child_desc = NULL;
    const void *child = NULL;
    int child_found = 0;
    size_t segment_end = segment_start;
    while (segment_end < path.len && path.data[segment_end] != '.')
      ++segment_end;
    if (segment_end == segment_start) return JINJA_CMETA_ERR_RENDER;

    if (first) {
      JINJA_CMETA_NODE *candidate;
      JINJA_CMETA_NODE *binding = jinja_find_loop_alias(
          context, path.data + segment_start, segment_end - segment_start);
      if (binding != NULL) {
        current = *binding;
        if (segment_end == path.len) {
          *result = current;
          *found = 1;
          return JINJA_CMETA_OK;
        }
        segment_start = segment_end + 1u;
        first = 0;
        continue;
      }
      for (candidate = context; candidate != NULL; candidate = candidate->parent) {
        JINJA_CMETA_STATUS status;
        if (candidate == &provider->shared.nodes[0] && !provider->instance->root_visible) continue;
        if (candidate->expression_kind == JINJA_CMETA_EXPRESSION_CALL) continue;
        if (candidate->expression_kind == JINJA_CMETA_EXPRESSION_RANGE) {
          const int64_t *property = jinja_range_property(
              &candidate->range, path.data + segment_start, segment_end - segment_start);
          if (property != NULL) {
            current = (JINJA_CMETA_NODE){
                .object = property, .desc = &jinja_cmeta_integer_desc, .parent = candidate};
            break;
          }
        }
        if (!cmeta_data_desc_valid(candidate->desc) || candidate->object == NULL)
          return JINJA_CMETA_ERR_METADATA;
        if (candidate->desc->kind != CMETA_DATA_STRUCT) continue;
        status = jinja_struct_field_read(&provider->shared.field_name, provider->shared.memory, jinja_node_view(candidate),
            vstr_from_buf(path.data + segment_start, segment_end - segment_start),
            &child_desc, &child, &child_found);
        if (status != JINJA_CMETA_OK) return status;
        if (!child_found) continue;
        current.object = child;
        current.desc = child_desc;
        current.parent = candidate;
        break;
      }
      if (candidate == NULL)
        return segment_end == path.len ? JINJA_CMETA_OK : JINJA_CMETA_ERR_RENDER;
      first = 0;
    } else {
      if (current.expression_kind == JINJA_CMETA_EXPRESSION_RANGE) {
        JINJA_CMETA_VALUE member;
        JINJA_CMETA_NODE *value;
        if (!jinja_range_named_value(&current.range,
            vstr_from_buf(path.data + segment_start, segment_end - segment_start), &member))
          return segment_end == path.len ? JINJA_CMETA_OK : JINJA_CMETA_ERR_RENDER;
        value = jinja_provider_value_node(provider, &member, context);
        if (value == NULL) return provider->shared.status;
        current = *value;
      } else if (current.expression_kind == JINJA_CMETA_EXPRESSION_CALL) {
        return segment_end == path.len ? JINJA_CMETA_OK : JINJA_CMETA_ERR_RENDER;
      } else {
        if (!cmeta_data_desc_valid(current.desc) || current.object == NULL)
          return JINJA_CMETA_ERR_METADATA;
        if (current.desc->kind != CMETA_DATA_STRUCT)
          return segment_end == path.len ? JINJA_CMETA_OK : JINJA_CMETA_ERR_RENDER;
        {
          JINJA_CMETA_STATUS status = jinja_struct_field_read(&provider->shared.field_name, provider->shared.memory, jinja_node_view(&current),
              vstr_from_buf(path.data + segment_start, segment_end - segment_start),
              &child_desc, &child, &child_found);
          if (status != JINJA_CMETA_OK) return status;
        }
        if (!child_found)
          return segment_end == path.len ? JINJA_CMETA_OK : JINJA_CMETA_ERR_RENDER;
        current.object = child;
        current.desc = child_desc;
      }
    }

    if (segment_end == path.len) {
      *result = current;
      *found = 1;
      return JINJA_CMETA_OK;
    }
    segment_start = segment_end + 1u;
    if (segment_start == path.len) return JINJA_CMETA_ERR_RENDER;
  }
  return JINJA_CMETA_ERR_RENDER;
}

static JINJA_CMETA_STATUS jinja_value_from_operand(JINJA_CMETA_PROVIDER *provider,
                                                    JINJA_CMETA_NODE *context,
                                                    const JINJA_CMETA_OPERAND *operand,
                                                    JINJA_CMETA_VALUE *value) {
  if (operand == NULL || value == NULL) return JINJA_CMETA_ERR_RENDER;
  *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
  switch (operand->kind) {
  case JINJA_CMETA_OPERAND_BOOL:
    value->kind = JINJA_CMETA_VALUE_BOOL;
    value->boolean = operand->boolean != 0;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_OPERAND_INTEGER:
    value->kind = JINJA_CMETA_VALUE_INTEGER;
    value->integer = operand->integer;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_OPERAND_FLOAT:
    value->kind = JINJA_CMETA_VALUE_FLOAT;
    value->floating = operand->floating;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_OPERAND_STRING:
    if (!vstr_is_valid(operand->text)) return JINJA_CMETA_ERR_RENDER;
    value->kind = JINJA_CMETA_VALUE_STRING;
    value->string = operand->text;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_OPERAND_PATH:
    return jinja_resolve_value_path(provider, context, operand->text, value);
  }
  return JINJA_CMETA_ERR_RENDER;
}


JINJA_CMETA_STATUS jinja_value_truthy(JINJA_CMETA_PROVIDER *provider,
                                             const JINJA_CMETA_VALUE *value, int *result) {
  if (provider == NULL || value == NULL || result == NULL) return JINJA_CMETA_ERR_RENDER;
  if (provider->shared.semantics.strict_undefined && value->kind == JINJA_CMETA_VALUE_UNDEFINED)
    return JINJA_CMETA_ERR_RENDER;
  switch (value->kind) {
  case JINJA_CMETA_VALUE_LOOP: {
    JINJA_CMETA_VALUE length;
    JINJA_CMETA_STATUS status = jinja_loop_attribute(provider, value->loop, vstr_from_cstr("length"), &length);
    if (status == JINJA_CMETA_OK) *result = length.integer != 0;
    return status;
  }
  case JINJA_CMETA_VALUE_CALLABLE:
  case JINJA_CMETA_VALUE_ITERATOR:
  case JINJA_CMETA_VALUE_NAMESPACE:
  case JINJA_CMETA_VALUE_CYCLER:
  case JINJA_CMETA_VALUE_JOINER:
  case JINJA_CMETA_VALUE_MODULE:
  case JINJA_CMETA_VALUE_TEMPLATE:
    *result = 1;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_MISSING:
    *result = 1;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_RANGE:
    *result = value->range.count != 0u;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_UNDEFINED:
  case JINJA_CMETA_VALUE_NONE:
    *result = 0;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_BOOL:
    *result = value->boolean != false;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_INTEGER:
    *result = value->integer != 0;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_FLOAT:
    *result = value->floating != 0.0;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_STRING:
    *result = value->string.len != 0u;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_BORROWED:
    *result = jinja_borrowed_truthy(provider, value->borrowed);
    return provider->shared.status;
  case JINJA_CMETA_VALUE_LIST:
  case JINJA_CMETA_VALUE_TUPLE:
  case JINJA_CMETA_VALUE_DICT:
    *result = value->collection_item_count != 0u;
    return JINJA_CMETA_OK;
  }
  return JINJA_CMETA_ERR_RENDER;
}


JINJA_CMETA_STATUS jinja_ensure_collection_storage(JINJA_CMETA_PROVIDER *provider,
                                                         size_t count) {
  if (count > jinja_value_slot_limit(provider) - provider->shared.collection_value_count)
    return JINJA_CMETA_ERR_CAPACITY;
  return jinja_cmeta_values_prepare(&provider->shared.values,
      provider->shared.collection_value_count, count);
}

/* Publish a new immutable snapshot without changing the input snapshot.
 * O(fields) copying per write; old snapshots and borrowed payloads live until
 * render cleanup. The existing collection workspace bounds cumulative writes. */
static JINJA_CMETA_STATUS jinja_dict_snapshot_write(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *dict, const JINJA_CMETA_VALUE *key, const JINJA_CMETA_VALUE *value) {
  size_t position = dict->collection_item_count;
  size_t count = dict->collection_item_count;
  size_t offset = provider->shared.collection_value_count;
  int hashable;
  JINJA_CMETA_STATUS status = jinja_dict_key_hashable(&provider->shared.semantics, key, &hashable);
  if (status != JINJA_CMETA_OK) return status;
  if (!hashable) return JINJA_CMETA_ERR_RENDER;
  for (size_t i = 0u; i < count; ++i) {
    int equal;
    status = jinja_dict_key_equal(&provider->shared.semantics, key, &dict->collection_values[i * 2u], 0u, &equal);
    if (status != JINJA_CMETA_OK) return status;
    if (equal) { position = i; break; }
  }
  if (position == count) {
    if (count >= provider->shared.semantics.node_capacity) return JINJA_CMETA_ERR_CAPACITY;
    ++count;
  }
  if (offset > jinja_value_slot_limit(provider) ||
      count > (jinja_value_slot_limit(provider) - offset) / 2u)
    return JINJA_CMETA_ERR_CAPACITY;
  status = jinja_ensure_collection_storage(provider, count * 2u);
  if (status != JINJA_CMETA_OK) return status;
  JINJA_CMETA_VALUE *fields = jinja_cmeta_values_at(&provider->shared.values, offset);
  if (dict->collection_item_count != 0u)
    memcpy(fields, dict->collection_values, dict->collection_item_count * 2u * sizeof(*fields));
  if (position == dict->collection_item_count) {
    fields[position * 2u] = *key;
    status = jinja_value_identify(provider, &fields[position * 2u]);
    if (status != JINJA_CMETA_OK) return status;
  }
  fields[position * 2u + 1u] = *value;
  status = jinja_value_identify(provider, &fields[position * 2u + 1u]);
  if (status != JINJA_CMETA_OK) return status;
  provider->shared.collection_value_count += count * 2u;
  dict->collection_values = fields;
  dict->collection_item_count = count;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_evaluate_collection(JINJA_CMETA_PROVIDER *provider,
                                                    JINJA_CMETA_NODE *context,
                                                    const JINJA_CMETA_EXPRESSION_NODE *expression,
                                                    size_t depth, JINJA_CMETA_VALUE *value) {
  const int dict = expression->kind == JINJA_CMETA_EXPRESSION_DICT;
  const size_t width = dict ? 2u : 1u;
  const size_t table_count =
      dict ? provider->instance->templ->dict_entry_count : provider->instance->templ->collection_item_count;
  size_t count;
  size_t offset;
  size_t i;
  if (expression->first_collection_item > table_count ||
      expression->collection_item_count > table_count - expression->first_collection_item ||
      expression->collection_item_count > SIZE_MAX / width)
    return JINJA_CMETA_ERR_RENDER;
  count = expression->collection_item_count * width;
  if (provider->shared.collection_value_count > jinja_value_slot_limit(provider) ||
      count > jinja_value_slot_limit(provider) - provider->shared.collection_value_count)
    return JINJA_CMETA_ERR_CAPACITY;
  JINJA_CMETA_STATUS storage_status = jinja_ensure_collection_storage(provider, count);
  if (storage_status != JINJA_CMETA_OK) return storage_status;
  offset = provider->shared.collection_value_count;
  /* Reserve before recursion; nested collection snapshots never move or overwrite parents. */
  provider->shared.collection_value_count += count;
  for (i = 0u; i < count; ++i) {
    size_t expression_index;
    JINJA_CMETA_VALUE *item = jinja_cmeta_values_at(&provider->shared.values, offset + i);
    JINJA_CMETA_STATUS status;
    if (dict) {
      const JINJA_CMETA_DICT_ENTRY *entry;
      if (provider->instance->templ->dict_entries == NULL) return JINJA_CMETA_ERR_RENDER;
      entry = &provider->instance->templ->dict_entries[expression->first_collection_item + i / width];
      expression_index = i % width == 0u ? entry->key_node : entry->value_node;
    } else {
      if (provider->instance->templ->collection_items == NULL) return JINJA_CMETA_ERR_RENDER;
      expression_index = provider->instance->templ->collection_items[expression->first_collection_item + i].value_node;
    }
    status = jinja_expression_value(provider, context, expression_index, depth + 1u, item);
    if (status != JINJA_CMETA_OK) return status;
  }
  value->kind = dict                                              ? JINJA_CMETA_VALUE_DICT
                : expression->kind == JINJA_CMETA_EXPRESSION_LIST ? JINJA_CMETA_VALUE_LIST
                                                                  : JINJA_CMETA_VALUE_TUPLE;
  value->collection_item_count = expression->collection_item_count;
  value->collection_values = count != 0u ? jinja_cmeta_values_at(&provider->shared.values, offset) : NULL;
  if (dict) {
    size_t ignored;
    return jinja_dict_unique_count(&provider->shared.semantics, value, depth, &ignored);
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_invoke_function(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_CLOSURE *closure, const JINJA_CMETA_CALL_INPUT *input,
    JINJA_CMETA_VALUE *value);

static JINJA_CMETA_STATUS jinja_invoke_loop(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *sequence, const JINJA_CMETA_CALL_INPUT *call, JINJA_CMETA_VALUE *value);

static JINJA_CMETA_STATUS jinja_collect_call_input(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, const JINJA_CMETA_EXPRESSION_NODE *expression,
    size_t index, size_t depth, JINJA_CMETA_VALUE *arguments, JINJA_CMETA_CALL_INPUT *input);

static JINJA_CMETA_STATUS jinja_evaluate_recursive_loop(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, const JINJA_CMETA_EXPRESSION_NODE *expression,
    size_t expression_index, size_t depth, JINJA_CMETA_VALUE *value, JINJA_CMETA_VALUE *arguments);

static JINJA_CMETA_STATUS jinja_call_loop_method(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *sequence, JINJA_CMETA_EXPRESSION_KIND kind,
    const JINJA_CMETA_CALL_INPUT *input, size_t depth, JINJA_CMETA_VALUE *value) {
  if (sequence == NULL || sequence->loop_current == NULL || input->positional != input->count)
    return JINJA_CMETA_ERR_RENDER;
  const JINJA_CMETA_NODE *loop = sequence->loop_current;
  const JINJA_CMETA_VALUE *arguments = input->values;
  size_t count = input->count;
  size_t i;
  JINJA_CMETA_STATUS status;
  if (kind == JINJA_CMETA_EXPRESSION_LOOP_CYCLE) {
    if (count == 0u) return JINJA_CMETA_ERR_RENDER;
    *value = arguments[loop->loop_index % count];
    return JINJA_CMETA_OK;
  }

  if (kind == JINJA_CMETA_EXPRESSION_LOOP_CHANGED) {
    int changed = !sequence->changed_initialized ||
                  sequence->changed_value_count != count;

    if (!changed) {
      if (sequence->changed_value_offset > provider->shared.changed_value_count ||
          sequence->changed_value_count >
              provider->shared.changed_value_count - sequence->changed_value_offset)
        return JINJA_CMETA_ERR_RENDER;
      for (i = 0u; i < count; ++i) {
        int equal = 0;
        status = jinja_container_equal(&provider->shared.semantics, &provider->shared.changed_values[sequence->changed_value_offset + i], &arguments[i],
            depth + 1u, &equal);
        if (status != JINJA_CMETA_OK) return status;
        if (!equal) {
          changed = 1;
          break;
        }
      }
    }
    if (changed) {
      if (!sequence->changed_initialized ||
          sequence->changed_value_count != count) {
        if (provider->shared.changed_value_count > provider->shared.changed_value_capacity ||
            count >
                provider->shared.changed_value_capacity - provider->shared.changed_value_count)
          return JINJA_CMETA_ERR_CAPACITY;
        sequence->changed_value_offset = provider->shared.changed_value_count;
        provider->shared.changed_value_count += count;
        sequence->changed_value_count = count;
      }
      if (count != 0u)
        memcpy(provider->shared.changed_values + sequence->changed_value_offset, arguments,
               count * sizeof(arguments[0]));
      sequence->changed_initialized = 1;
    }
    value->kind = JINJA_CMETA_VALUE_BOOL;
    value->boolean = changed != 0;
    return JINJA_CMETA_OK;
  }

  return JINJA_CMETA_ERR_RENDER;
}

static JINJA_CMETA_STATUS jinja_evaluate_loop_call(JINJA_CMETA_PROVIDER *provider,
                                                   JINJA_CMETA_NODE *context,
                                                   const JINJA_CMETA_EXPRESSION_NODE *expression,
                                                   size_t expression_index, size_t depth,
                                                   JINJA_CMETA_VALUE *value,
                                                   JINJA_CMETA_VALUE *arguments) {
  JINJA_CMETA_NODE *loop;
  JINJA_CMETA_STATUS status;

  if (provider == NULL || context == NULL || expression == NULL || value == NULL ||
      provider->instance->templ == NULL ||
      expression->collection_item_count > JINJA_CMETA_MAX_COMPILED_EXPRESSIONS ||
      expression->first_collection_item > provider->instance->templ->collection_item_count ||
      expression->collection_item_count >
          provider->instance->templ->collection_item_count - expression->first_collection_item ||
      (expression->collection_item_count != 0u && provider->instance->templ->collection_items == NULL))
    return JINJA_CMETA_ERR_RENDER;

  const JINJA_CMETA_VALUE *bound_loop = jinja_binding_find(provider, vstr_from_cstr("loop"));
  if (provider->shared.status != JINJA_CMETA_OK) return provider->shared.status;
  loop = bound_loop != NULL && bound_loop->kind == JINJA_CMETA_VALUE_LOOP && bound_loop->loop != NULL
      ? bound_loop->loop->loop_current : jinja_nearest_loop_node(context);
  if (loop == NULL || loop->loop_sequence == NULL || loop->loop_length == 0u ||
      loop->loop_index >= loop->loop_length)
    return JINJA_CMETA_ERR_RENDER;

  JINJA_CMETA_CALL_INPUT input = {0};
  status = jinja_collect_call_input(provider, context, expression, expression_index, depth, arguments, &input);
  if (status != JINJA_CMETA_OK) return status;
  if (bound_loop != NULL && bound_loop->kind != JINJA_CMETA_VALUE_LOOP) return JINJA_CMETA_ERR_RENDER;
  return jinja_call_loop_method(provider, loop->loop_sequence, expression->kind, &input, depth, value);
}


static JINJA_CMETA_STATUS jinja_call_range_method(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *receiver, const JINJA_CMETA_VALUE *argument, JINJA_CMETA_VALUE *value) {
  uint64_t position;
  int found;
  JINJA_CMETA_STATUS status = jinja_range_find(provider->shared.semantics.max_string_bytes, &receiver->callable.range, argument, &found, &position);
  if (status != JINJA_CMETA_OK) return status;
  value->kind = JINJA_CMETA_VALUE_INTEGER;
  if (receiver->callable.kind == JINJA_CMETA_EXPRESSION_RANGE_COUNT) value->integer = found ? 1 : 0;
  else {
    if (!found) return JINJA_CMETA_ERR_RENDER;
    if (position > INT64_MAX) return JINJA_CMETA_ERR_CAPACITY;
    value->integer = (int64_t)position;
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_build_range(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *evaluated, size_t count, JINJA_CMETA_VALUE *value) {
  enum { RANGE_MAX_ARGUMENTS = 3 };
  int64_t arguments[RANGE_MAX_ARGUMENTS] = {0};
  JINJA_CMETA_RANGE range = {.step = 1};
  if (count == 0u || count > RANGE_MAX_ARGUMENTS) return JINJA_CMETA_ERR_RENDER;
  for (size_t i = 0u; i < count; ++i) {
    int valid;
    JINJA_CMETA_STATUS status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, &evaluated[i], &arguments[i], &valid);
    if (status != JINJA_CMETA_OK) return status;
    if (!valid) return JINJA_CMETA_ERR_RENDER;
  }
  if (count == 1u) range.stop = arguments[0];
  else {
    range.start = arguments[0];
    range.stop = arguments[1];
    if (count == RANGE_MAX_ARGUMENTS) range.step = arguments[2];
  }
  if (range.step == 0) return JINJA_CMETA_ERR_RENDER;
  if ((range.step > 0 && range.start < range.stop) ||
      (range.step < 0 && range.start > range.stop)) {
    uint64_t distance = range.step > 0 ? (uint64_t)range.stop - (uint64_t)range.start
                                       : (uint64_t)range.start - (uint64_t)range.stop;
    uint64_t stride = range.step > 0 ? (uint64_t)range.step : UINT64_C(0) - (uint64_t)range.step;
    range.count = UINT64_C(1) + (distance - UINT64_C(1)) / stride;
  }
  if (provider->shared.range_identity == SIZE_MAX) return JINJA_CMETA_ERR_CAPACITY;
  range.identity = ++provider->shared.range_identity;
  value->kind = JINJA_CMETA_VALUE_RANGE;
  value->range = range;
  return JINJA_CMETA_OK;
}


JINJA_CMETA_STATUS jinja_lookup_struct_item(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_BORROWED_VIEW base, vstr name, JINJA_CMETA_VALUE *result) {
  const cmeta_data_desc *child_desc = NULL;
  const void *child = NULL;
  int found = 0;
  JINJA_CMETA_STATUS status = jinja_struct_field_read(
      &provider->shared.field_name, provider->shared.memory, base, name, &child_desc, &child, &found);
  if (status != JINJA_CMETA_OK) return status;
  if (!found) {
    result->kind = JINJA_CMETA_VALUE_UNDEFINED;
    return JINJA_CMETA_OK;
  }
  result->kind = JINJA_CMETA_VALUE_BORROWED;
  result->borrowed =
      (JINJA_CMETA_BORROWED_VIEW){.object = child, .desc = child_desc};
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_macro_attribute(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_CLOSURE *closure, vstr name, JINJA_CMETA_VALUE *result) {
  if (closure == NULL || closure->instance == NULL) return JINJA_CMETA_ERR_METADATA;
  const JINJA_CMETA_TEMPLATE *templ = closure->instance->templ;
  if (closure->function >= templ->function_count)
    return JINJA_CMETA_ERR_METADATA;
  const JINJA_CMETA_FUNCTION *function = &templ->functions[closure->function];
  if (vstr_eq(name, vstr_from_cstr("name"))) {
    *result = function->name_length == 0u
        ? (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_NONE}
        : (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
            .identity = {.source = &function->name_offset},
            .string = vstr_from_buf(templ->program_strings + function->name_offset,
                function->name_length)};
  } else if (vstr_eq(name, vstr_from_cstr("arguments"))) {
    const size_t count = function->parameter_count;
    const size_t offset = provider->shared.collection_value_count;
    if (offset > jinja_value_slot_limit(provider) || count > jinja_value_slot_limit(provider) - offset)
      return JINJA_CMETA_ERR_CAPACITY;
    JINJA_CMETA_STATUS status = jinja_ensure_collection_storage(provider, count);
    if (status != JINJA_CMETA_OK) return status;
    for (size_t i = 0u; i < count; ++i) {
      const JINJA_CMETA_PARAMETER *parameter = &templ->parameters[function->first_parameter + i];
      (*jinja_cmeta_values_at(&provider->shared.values, offset + i)) = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
          .identity = {.source = &parameter->name_offset},
          .string = vstr_from_buf(templ->program_strings + parameter->name_offset,
              parameter->name_length)};
    }
    provider->shared.collection_value_count += count;
    *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_TUPLE,
        .identity = {.source = &function->first_parameter},
        .collection_item_count = count,
        .collection_values = count == 0u ? NULL : jinja_cmeta_values_at(&provider->shared.values, offset)};
  } else {
    int flag;
    if (vstr_eq(name, vstr_from_cstr("catch_kwargs"))) flag = function->accepts_kwargs;
    else if (vstr_eq(name, vstr_from_cstr("catch_varargs"))) flag = function->accepts_varargs;
    else if (vstr_eq(name, vstr_from_cstr("caller"))) flag = function->uses_caller;
    else if (vstr_eq(name, vstr_from_cstr("explicit_caller"))) {
      flag = 0;
      for (size_t i = 0u; i < function->parameter_count; ++i) {
        const JINJA_CMETA_PARAMETER *parameter = &templ->parameters[function->first_parameter + i];
        if (vstr_eq(vstr_from_buf(templ->program_strings + parameter->name_offset,
            parameter->name_length), vstr_from_cstr("caller"))) { flag = 1; break; }
      }
    } else return JINJA_CMETA_OK;
    *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_BOOL, .boolean = flag != 0};
  }
  return JINJA_CMETA_OK;
}

static void jinja_helper_attribute(const JINJA_CMETA_VALUE *base, vstr name, JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_HELPER *helper = base->helper;
  JINJA_CMETA_EXPRESSION_KIND method = 0;
  if (base->kind == JINJA_CMETA_VALUE_CYCLER) {
    if (vstr_eq(name, vstr_from_cstr("current"))) *result = helper->value.collection_values[helper->position];
    else if (vstr_eq(name, vstr_from_cstr("items"))) *result = helper->value;
    else if (vstr_eq(name, vstr_from_cstr("pos")))
      *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_INTEGER, .integer = (int64_t)helper->position};
    else if (vstr_eq(name, vstr_from_cstr("next")) || vstr_eq(name, vstr_from_cstr("__next__")))
      method = JINJA_CMETA_EXPRESSION_CYCLER_NEXT;
    else if (vstr_eq(name, vstr_from_cstr("reset"))) method = JINJA_CMETA_EXPRESSION_CYCLER_RESET;
  } else {
    if (vstr_eq(name, vstr_from_cstr("sep"))) *result = helper->value;
    else if (vstr_eq(name, vstr_from_cstr("used")))
      *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_BOOL, .boolean = helper->position != 0u};
    else if (vstr_eq(name, vstr_from_cstr("__call__"))) method = JINJA_CMETA_EXPRESSION_JOINER_CALL;
  }
  if (method != 0)
    *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_CALLABLE, .callable = {.kind = method, .helper = helper}};
}


JINJA_CMETA_STATUS jinja_lookup_item(JINJA_CMETA_PROVIDER *provider,
                                            const JINJA_CMETA_VALUE *base,
                                            const JINJA_CMETA_VALUE *key, size_t depth,
                                            JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_STATUS status;
  int64_t index = 0;
  int valid = 0;

  if (provider == NULL || base == NULL || key == NULL || result == NULL)
    return JINJA_CMETA_ERR_RENDER;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
  if (base->kind == JINJA_CMETA_VALUE_UNDEFINED) return JINJA_CMETA_ERR_RENDER;
  if (base->kind == JINJA_CMETA_VALUE_CYCLER || base->kind == JINJA_CMETA_VALUE_JOINER) {
    vstr name;
    status = jinja_lookup_string_key(provider->shared.semantics.max_string_bytes, key, &name, &valid);
    if (status != JINJA_CMETA_OK || !valid) return status;
    jinja_helper_attribute(base, name, result);
    return JINJA_CMETA_OK;
  }
  if (base->kind == JINJA_CMETA_VALUE_TEMPLATE || base->kind == JINJA_CMETA_VALUE_MODULE) {
    vstr name;
    status = jinja_lookup_string_key(provider->shared.semantics.max_string_bytes, key, &name, &valid);
    if (status != JINJA_CMETA_OK || !valid) return status;
    if (base->instance == NULL) return JINJA_CMETA_ERR_METADATA;
    if (base->kind == JINJA_CMETA_VALUE_MODULE)
      return jinja_module_export(base->instance, name, result);
    return jinja_block_value(provider, base->instance, name, base->template_context, result);
  }
  if (base->kind == JINJA_CMETA_VALUE_LOOP) {
    vstr name;
    status = jinja_lookup_string_key(provider->shared.semantics.max_string_bytes, key, &name, &valid);
    if (status != JINJA_CMETA_OK || !valid) return status;
    return jinja_loop_attribute(provider, base->loop, name, result);
  }
  if (base->kind == JINJA_CMETA_VALUE_CALLABLE && base->callable.kind == JINJA_CMETA_EXPRESSION_MACRO) {
    vstr name;
    status = jinja_lookup_string_key(provider->shared.semantics.max_string_bytes, key, &name, &valid);
    if (status != JINJA_CMETA_OK || !valid) return status;
    return jinja_macro_attribute(provider, base->callable.closure, name, result);
  }
  if (base->kind == JINJA_CMETA_VALUE_CALLABLE && base->callable.kind == JINJA_CMETA_EXPRESSION_BLOCK) {
    vstr name;
    status = jinja_lookup_string_key(provider->shared.semantics.max_string_bytes, key, &name, &valid);
    if (status != JINJA_CMETA_OK || !valid) return status;
    if (vstr_eq(name, vstr_from_cstr("super")))
      return jinja_super_value(provider, base->callable.closure, result);
    if (vstr_eq(name, vstr_from_cstr("name"))) {
      if (base->callable.closure == NULL || base->callable.closure->instance == NULL ||
          base->callable.closure->function >= base->callable.closure->instance->templ->function_count)
        return JINJA_CMETA_ERR_METADATA;
      const JINJA_CMETA_TEMPLATE *templ = base->callable.closure->instance->templ;
      const JINJA_CMETA_FUNCTION *function = &templ->functions[base->callable.closure->function];
      *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
          .string = vstr_from_buf(templ->program_strings + function->name_offset, function->name_length)};
    }
    return JINJA_CMETA_OK;
  }
  if (base->kind == JINJA_CMETA_VALUE_NAMESPACE) {
    int found;
    if (base->namespace_dict == NULL) return JINJA_CMETA_ERR_RENDER;
    if (!jinja_value_is_string(key)) return JINJA_CMETA_OK;
    return jinja_dict_lookup(&provider->shared.semantics, base->namespace_dict, key, depth, result, &found);
  }

  if (base->kind == JINJA_CMETA_VALUE_RANGE) {
    uint64_t position;
    if (key->kind == JINJA_CMETA_VALUE_STRING) {
      jinja_range_named_value(&base->range, key->string, result);
      return JINJA_CMETA_OK;
    } else {
      status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, key, &index, &valid);
      if (status != JINJA_CMETA_OK || !valid) return status;
      if (index < 0) {
        uint64_t magnitude = UINT64_C(0) - (uint64_t)index;
        if (magnitude > base->range.count) return JINJA_CMETA_OK;
        position = base->range.count - magnitude;
      } else position = (uint64_t)index;
      if (position >= base->range.count) return JINJA_CMETA_OK;
      index = jinja_range_item(&base->range, position);
    }
    result->kind = JINJA_CMETA_VALUE_INTEGER;
    result->integer = index;
    return JINJA_CMETA_OK;
  }

  if (base->kind == JINJA_CMETA_VALUE_DICT) {
    int found;
    status = jinja_dict_lookup(&provider->shared.semantics, base, key, depth, result, &found);
    if (status != JINJA_CMETA_OK) return status;
    if (!found) *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
    return JINJA_CMETA_OK;
  }
  if (base->kind == JINJA_CMETA_VALUE_TUPLE &&
      base->identity.source == &jinja_groupby_identity) {
    vstr name;
    status = jinja_lookup_string_key(provider->shared.semantics.max_string_bytes, key, &name, &valid);
    if (status != JINJA_CMETA_OK) return status;
    if (valid) {
      if (vstr_eq(name, vstr_from_cstr("grouper"))) *result = base->collection_values[0];
      else if (vstr_eq(name, vstr_from_cstr("list"))) *result = base->collection_values[1];
      return JINJA_CMETA_OK;
    }
  }
  if (jinja_value_is_collection(base->kind)) {
    size_t normalized;
    status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, key, &index, &valid);
    if (status != JINJA_CMETA_OK || !valid ||
        !jinja_normalize_lookup_index(index, base->collection_item_count, &normalized))
      return status;
    return jinja_collection_item_value(&provider->shared.semantics, base, normalized, depth, result);
  }

  if (base->kind == JINJA_CMETA_VALUE_STRING ||
      (base->kind == JINJA_CMETA_VALUE_BORROWED && base->borrowed.desc != NULL &&
       base->borrowed.desc->kind == CMETA_DATA_STRING)) {
    JINJA_CMETA_SCALAR scalar;
    vstr input;
    vstr selected;
    int found;

    status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, key, &index, &valid);
    if (status != JINJA_CMETA_OK || !valid) return status;
    status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, base, &scalar);
    if (status != JINJA_CMETA_OK) return status;
    if (scalar.kind != JINJA_CMETA_SCALAR_STRING) return JINJA_CMETA_ERR_METADATA;
    input = vstr_from_buf((const char *)scalar.data, scalar.size);
    status = jinja_utf8_scalar_lookup(input, index, &selected, &found);
    if (status != JINJA_CMETA_OK || !found) return status;
    result->kind = JINJA_CMETA_VALUE_STRING;
    result->string = selected;
    result->string_safe = jinja_value_is_safe(base);
    return JINJA_CMETA_OK;
  }

  if (base->kind != JINJA_CMETA_VALUE_BORROWED) return JINJA_CMETA_OK;
  if (base->borrowed.object == NULL || !cmeta_data_desc_valid(base->borrowed.desc))
    return JINJA_CMETA_ERR_METADATA;
  if (jinja_is_map_desc(base->borrowed.desc))
    return jinja_map_lookup(&provider->shared.semantics, base->borrowed, key, depth, result);
  if (jinja_is_sequence_desc(base->borrowed.desc)) {
    const void *element = NULL;
    const cmeta_data_desc *element_data = NULL;
    size_t count = 0u;
    size_t normalized;

    status = jinja_collection_length(base->borrowed, &count);
    if (status != JINJA_CMETA_OK) return status;
    status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, key, &index, &valid);
    if (status != JINJA_CMETA_OK || !valid ||
        !jinja_normalize_lookup_index(index, count, &normalized))
      return status;
    status = jinja_collection_element_at(
        base->borrowed, normalized, &element, &element_data, NULL);
    if (status != JINJA_CMETA_OK) return status;
    if (element == NULL || element_data == NULL) return JINJA_CMETA_ERR_METADATA;
    result->kind = JINJA_CMETA_VALUE_BORROWED;
    result->borrowed = (JINJA_CMETA_BORROWED_VIEW){
        .object = element, .desc = element_data};
    return JINJA_CMETA_OK;
  }
  if (base->borrowed.desc->kind == CMETA_DATA_STRUCT) {
    vstr name;
    status = jinja_lookup_string_key(provider->shared.semantics.max_string_bytes, key, &name, &valid);
    if (status != JINJA_CMETA_OK || !valid) return status;
    return jinja_lookup_struct_item(provider, base->borrowed, name, result);
  }
  return JINJA_CMETA_OK;
}

int jinja_cmeta_is_builtin_global(vstr name) {
  if (jinja_name_equal(name.data, name.len, "range")) return JINJA_CMETA_EXPRESSION_RANGE;
  if (jinja_name_equal(name.data, name.len, "dict")) return JINJA_CMETA_EXPRESSION_DICT_CALL;
  if (jinja_name_equal(name.data, name.len, "namespace")) return JINJA_CMETA_EXPRESSION_NAMESPACE;
  if (jinja_name_equal(name.data, name.len, "cycler")) return JINJA_CMETA_EXPRESSION_CYCLER;
  if (jinja_name_equal(name.data, name.len, "joiner")) return JINJA_CMETA_EXPRESSION_JOINER;
  return 0;
}

static JINJA_CMETA_EXPRESSION_KIND jinja_global_kind(vstr name) {
  if (jinja_name_equal(name.data, name.len, "range")) return JINJA_CMETA_EXPRESSION_RANGE;
  if (jinja_name_equal(name.data, name.len, "dict")) return JINJA_CMETA_EXPRESSION_DICT_CALL;
  if (jinja_name_equal(name.data, name.len, "namespace")) return JINJA_CMETA_EXPRESSION_NAMESPACE;
  if (jinja_name_equal(name.data, name.len, "cycler")) return JINJA_CMETA_EXPRESSION_CYCLER;
  if (jinja_name_equal(name.data, name.len, "joiner")) return JINJA_CMETA_EXPRESSION_JOINER;
  return 0;
}

static JINJA_CMETA_STATUS jinja_resolve_value_path(JINJA_CMETA_PROVIDER *provider,
                                                   JINJA_CMETA_NODE *context, vstr path,
                                                   JINJA_CMETA_VALUE *value) {
  size_t end = 0u;
  const JINJA_CMETA_VALUE *binding;
  JINJA_CMETA_STATUS status;
  if (!vstr_is_valid(path) || path.len == 0u) return JINJA_CMETA_ERR_RENDER;
  while (end < path.len && path.data[end] != '.') ++end;
  binding = jinja_binding_find(provider, vstr_from_buf(path.data, end));
  if (provider->shared.status != JINJA_CMETA_OK) return provider->shared.status;
  if (binding == NULL) {
    int found;
    JINJA_CMETA_NODE resolved;
    JINJA_CMETA_EXPRESSION_KIND builtin = jinja_global_kind(vstr_from_buf(path.data, end));
    *value = (JINJA_CMETA_VALUE){0};
    status = jinja_resolve_path(provider, context, builtin == 0 ? path : vstr_from_buf(path.data, end),
                                &resolved, &found);
    if (status != JINJA_CMETA_OK) return status;
    if (found) *value = jinja_value_from_node(&resolved);
    if (builtin == 0) {
      const JINJA_CMETA_CALLABLE *host = jinja_cmeta_env_find_function(
          provider->instance->templ->env, vstr_from_buf(path.data, end));
      if (host == NULL) host = jinja_cmeta_env_find_tag(
          provider->instance->templ->env, vstr_from_buf(path.data, end));
      if (host != NULL && !found)
        *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_CALLABLE, .callable = {.host = host}};
      return JINJA_CMETA_OK;
    }
    if (!found) *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_CALLABLE, .callable = {.kind = builtin}};
  }
  else *value = *binding;
  while (end < path.len) {
    size_t start = ++end;
    JINJA_CMETA_VALUE base = *value;
    JINJA_CMETA_VALUE key = {.kind = JINJA_CMETA_VALUE_STRING};
    while (end < path.len && path.data[end] != '.') ++end;
    if (end == start) return JINJA_CMETA_ERR_RENDER;
    key.string = vstr_from_buf(path.data + start, end - start);
    status = jinja_lookup_item(provider, &base, &key, 0u, value);
    if (status != JINJA_CMETA_OK) return status;
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_global_value(JINJA_CMETA_PROVIDER *provider,
    vstr name, JINJA_CMETA_VALUE *value) {
  JINJA_CMETA_TEMPLATE_INSTANCE *owner = provider->context->owner;
  if (owner == NULL) {
    for (size_t i = 0u; i < provider->context->count; ++i) {
      const JINJA_CMETA_VALUE *entry = &provider->context->entries[i * 2u];
      if (vstr_eq(entry->string, name)) { *value = entry[1]; return JINJA_CMETA_OK; }
    }
  } else if (owner->root_activation != NULL) {
    const JINJA_CMETA_LEXICAL_SCOPE *root = &owner->templ->lexical_scopes[0];
    for (size_t i = 0u; i < root->binding_count; ++i) {
      const size_t cell_index = owner->templ->cell_bindings[root->first_binding + i].cell;
      if (!vstr_eq(owner->templ->cells[cell_index].name, name)) continue;
      JINJA_CMETA_CELL_VALUE *cell;
      JINJA_CMETA_STATUS status = jinja_cmeta_activation_cell(owner->root_activation, cell_index, &cell);
      if (status != JINJA_CMETA_OK) return status;
      if (cell->bound && cell->value.kind != JINJA_CMETA_VALUE_MISSING) {
        *value = cell->value;
        return JINJA_CMETA_OK;
      }
      break;
    }
  }
  if (owner != NULL) {
    for (size_t i = 0u; i < provider->context->count; ++i) {
      const JINJA_CMETA_VALUE *entry = &provider->context->entries[i * 2u];
      if (vstr_eq(entry->string, name)) { *value = entry[1]; return JINJA_CMETA_OK; }
    }
  }
  int found = 0;
  JINJA_CMETA_NODE resolved;
  *value = (JINJA_CMETA_VALUE){0};
  JINJA_CMETA_STATUS status = jinja_resolve_path(provider, &provider->shared.nodes[0], name, &resolved, &found);
  if (status != JINJA_CMETA_OK) return status;
  if (found) {
    *value = jinja_value_from_node(&resolved);
    return JINJA_CMETA_OK;
  }
  const JINJA_CMETA_ENV_GLOBAL *global = jinja_cmeta_env_find_global(
      provider->instance->templ->env, name);
  if (global != NULL) {
    switch (global->value.kind) {
    case JINJA_CMETA_CALL_VALUE_UNDEFINED:
      *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
      break;
    case JINJA_CMETA_CALL_VALUE_NONE:
      *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_NONE};
      break;
    case JINJA_CMETA_CALL_VALUE_BOOL:
      *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_BOOL, .boolean = global->value.boolean};
      break;
    case JINJA_CMETA_CALL_VALUE_INTEGER:
      *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_INTEGER, .integer = global->value.integer};
      break;
    case JINJA_CMETA_CALL_VALUE_FLOAT:
      *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_FLOAT, .floating = global->value.floating};
      break;
    case JINJA_CMETA_CALL_VALUE_STRING:
      *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
          .string = global->value.string, .string_safe = global->value.string_safe};
      break;
    default:
      return JINJA_CMETA_ERR_METADATA;
    }
    return JINJA_CMETA_OK;
  }
  JINJA_CMETA_EXPRESSION_KIND kind = jinja_global_kind(name);
  if (kind != 0) *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_CALLABLE, .callable = {.kind = kind}};
  else {
    const JINJA_CMETA_CALLABLE *host = jinja_cmeta_env_find_function(
        provider->instance->templ->env, name);
    if (host == NULL) host = jinja_cmeta_env_find_tag(provider->instance->templ->env, name);
    if (host != NULL) *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_CALLABLE, .callable = {.host = host}};
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_scope_load(JINJA_CMETA_PROVIDER *provider,
    size_t scope, JINJA_CMETA_ACTIVATION *activation) {
  if (provider->instance->templ->lexical_scope_count == 0u) return JINJA_CMETA_ERR_METADATA;
  if (scope >= provider->instance->templ->lexical_scope_count) return JINJA_CMETA_ERR_METADATA;
  const JINJA_CMETA_LEXICAL_SCOPE *frame = &provider->instance->templ->lexical_scopes[scope];
  JINJA_CMETA_STATUS status;
  if (activation == NULL) return JINJA_CMETA_ERR_METADATA;
  provider->activation = activation;
  provider->lexical_scope = scope;
  if (provider->scope_depth != 0u)
    provider->scopes[provider->scope_depth - 1u].clear_scope = scope;
  for (size_t i = 0u; i < frame->binding_count; ++i) {
    const JINJA_CMETA_CELL_BINDING *binding = &provider->instance->templ->cell_bindings[frame->first_binding + i];
    JINJA_CMETA_CELL_VALUE *cell;
    status = jinja_cmeta_activation_cell(activation, binding->cell, &cell);
    if (status != JINJA_CMETA_OK) return status;
    *cell = (JINJA_CMETA_CELL_VALUE){0};
    if (binding->load == JINJA_CMETA_CELL_ALIAS) {
      JINJA_CMETA_CELL_VALUE *source;
      status = jinja_cmeta_activation_cell(activation, binding->source_cell, &source);
      if (status != JINJA_CMETA_OK) return status;
      *cell = *source;
    } else if (binding->load == JINJA_CMETA_CELL_RESOLVE) {
      status = jinja_global_value(provider, provider->instance->templ->cells[binding->cell].name, &cell->value);
      if (status != JINJA_CMETA_OK) return status;
      cell->bound = 1;
    } else if (binding->load == JINJA_CMETA_CELL_ARGUMENT && frame->parent == SIZE_MAX) {
      const vstr name = provider->instance->templ->cells[binding->cell].name;
      if (vstr_eq(name, vstr_from_cstr("self"))) {
        cell->value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_TEMPLATE,
            .instance = provider->instance->chain_root, .template_context = provider->context};
        status = jinja_value_identify(provider, &cell->value);
        if (status != JINJA_CMETA_OK) return status;
        cell->bound = 1;
      } else if (vstr_eq(name, vstr_from_cstr("super"))) {
        status = jinja_super_value(provider, provider->active_block, &cell->value);
        if (status != JINJA_CMETA_OK) return status;
        cell->bound = 1;
      }
    }
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_scope_initialize(JINJA_CMETA_PROVIDER *provider,
    size_t scope, JINJA_CMETA_ACTIVATION *parent) {
  if (provider->instance->templ->lexical_scope_count == 0u) return JINJA_CMETA_ERR_METADATA;
  if (scope >= provider->instance->templ->lexical_scope_count) return JINJA_CMETA_ERR_METADATA;
  const JINJA_CMETA_LEXICAL_SCOPE *frame = &provider->instance->templ->lexical_scopes[scope];
  JINJA_CMETA_ACTIVATION *activation = parent != NULL ? parent : provider->activation;
  if (frame->parent == SIZE_MAX ||
      frame->owner != provider->instance->templ->lexical_scopes[frame->parent].owner) {
    JINJA_CMETA_STATUS status = jinja_cmeta_activation_new_for_template(&provider->shared.cells, provider->instance->templ,
        frame->parent == SIZE_MAX ? NULL : activation, frame->owner, &activation);
    if (status != JINJA_CMETA_OK) return status;
  }
  return jinja_scope_load(provider, scope, activation);
}

static size_t jinja_scope_index(const JINJA_CMETA_PROVIDER *provider,
    size_t pc, JINJA_CMETA_SCOPE_PART part) {
  size_t offset = provider->instance->templ->instructions[pc].source_offset;
  for (size_t i = 1u; i < provider->instance->templ->lexical_scope_count; ++i) {
    const JINJA_CMETA_LEXICAL_SCOPE *scope = &provider->instance->templ->lexical_scopes[i];
    if (scope->source_offset == offset && scope->part == part)
      return i;
  }
  return SIZE_MAX;
}

static JINJA_CMETA_STATUS jinja_scope_at(JINJA_CMETA_PROVIDER *provider,
    size_t pc, JINJA_CMETA_SCOPE_PART part, JINJA_CMETA_ACTIVATION *parent) {
  if (provider->instance->templ->lexical_scope_count == 0u) return JINJA_CMETA_ERR_METADATA;
  return jinja_scope_initialize(provider, jinja_scope_index(provider, pc, part), parent);
}

static JINJA_CMETA_STATUS jinja_loop_bind(JINJA_CMETA_PROVIDER *provider, JINJA_CMETA_NODE *node) {
  if (provider->activation == NULL) return JINJA_CMETA_ERR_METADATA;
  const JINJA_CMETA_CELL_BINDING *binding = jinja_lexical_binding(provider, vstr_from_cstr("loop"), 1);
  if (binding == NULL || binding->load != JINJA_CMETA_CELL_ARGUMENT) return JINJA_CMETA_OK;
  JINJA_CMETA_VALUE value = {.kind = JINJA_CMETA_VALUE_LOOP, .loop = node->loop_sequence};
  return jinja_binding_write(provider, vstr_from_cstr("loop"), &value);
}

int jinja_string_bytes_fit(const JINJA_CMETA_PROVIDER *provider, size_t size) {
  return provider->shared.slice_byte_count <= provider->shared.semantics.max_string_bytes &&
      provider->shared.pending_string_bytes <= provider->shared.semantics.max_string_bytes - provider->shared.slice_byte_count &&
      size <= provider->shared.semantics.max_string_bytes - provider->shared.slice_byte_count - provider->shared.pending_string_bytes;
}

JINJA_CMETA_STATUS jinja_value_identify(JINJA_CMETA_PROVIDER *provider, JINJA_CMETA_VALUE *value) {
  if (value->identity.serial != 0u || value->identity.source != NULL) return JINJA_CMETA_OK;
  if (value->kind == JINJA_CMETA_VALUE_BORROWED && value->borrowed.object != NULL) {
    value->identity = (JINJA_CMETA_IDENTITY){.source = value->borrowed.object, .type = value->borrowed.desc};
    return JINJA_CMETA_OK;
  }
  if (provider->shared.value_identity == SIZE_MAX) return JINJA_CMETA_ERR_CAPACITY;
  value->identity.serial = ++provider->shared.value_identity;
  return JINJA_CMETA_OK;
}

/* Arguments are fully evaluated before retaining the mapping assembly scratch. */
JINJA_CMETA_STATUS jinja_build_mapping(JINJA_CMETA_PROVIDER *provider,
    const vstr *keywords, size_t count,
    JINJA_CMETA_EXPRESSION_KIND kind, size_t positional,
    JINJA_CMETA_VALUE *value, JINJA_CMETA_VALUE *arguments) {
  JINJA_CMETA_VALUE dict = {.kind = JINJA_CMETA_VALUE_DICT};
  JINJA_CMETA_STATUS status;
  if (kind == JINJA_CMETA_EXPRESSION_NAMESPACE &&
      provider->shared.namespace_count >= provider->shared.semantics.node_capacity) return JINJA_CMETA_ERR_CAPACITY;
  if (positional != 0u) {
    if (arguments[0].kind == JINJA_CMETA_VALUE_UNDEFINED) return JINJA_CMETA_ERR_RENDER;
    if (arguments[0].kind == JINJA_CMETA_VALUE_DICT) {
      for (size_t i = 0u; i < arguments[0].collection_item_count; ++i) {
        JINJA_CMETA_VALUE key, item;
        status = jinja_dict_entry_value(&provider->shared.semantics, &arguments[0], i, 0u, &key, &item);
        if (status == JINJA_CMETA_OK) status = jinja_dict_snapshot_write(provider, &dict, &key, &item);
        if (status != JINJA_CMETA_OK) return status;
      }
    } else {
      JINJA_CMETA_VALUE pairs;
      status = jinja_materialize_list(provider, &arguments[0], &pairs);
      if (status != JINJA_CMETA_OK) return status;
      for (size_t i = 0u; i < pairs.collection_item_count; ++i) {
        JINJA_CMETA_VALUE pair;
        JINJA_CMETA_VALUE source = pairs.collection_values[i];
        status = jinja_materialize_list(provider, &source, &pair);
        if (status != JINJA_CMETA_OK) return status;
        if (pair.collection_item_count != 2u) return JINJA_CMETA_ERR_RENDER;
        status = jinja_dict_snapshot_write(provider, &dict, &pair.collection_values[0], &pair.collection_values[1]);
        if (status != JINJA_CMETA_OK) return status;
      }
    }
  }
  for (size_t i = positional; i < count; ++i) {
    JINJA_CMETA_VALUE key = {.kind = JINJA_CMETA_VALUE_STRING,
        .string = keywords[i]};
    status = jinja_dict_snapshot_write(provider, &dict, &key, &arguments[i]);
    if (status != JINJA_CMETA_OK) return status;
  }
  if (kind == JINJA_CMETA_EXPRESSION_DICT_CALL) {
    *value = dict;
    return JINJA_CMETA_OK;
  }
  if (provider->shared.collection_value_count >= jinja_value_slot_limit(provider))
    return JINJA_CMETA_ERR_CAPACITY;
  status = jinja_ensure_collection_storage(provider, 1u);
  if (status != JINJA_CMETA_OK) return status;
  JINJA_CMETA_VALUE *handle = jinja_cmeta_values_at(&provider->shared.values, provider->shared.collection_value_count++);
  *handle = dict;
  ++provider->shared.namespace_count;
  *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_NAMESPACE, .namespace_dict = handle};
  return JINJA_CMETA_OK;
}

/* Non-expanded calls reuse their reserved snapshots. Expanded calls append to
 * the same LIFO workspace, so nested evaluation cannot overwrite outer values.
 * Duplicate checks are O(arguments^2), bounded by the shared 64-slot budget. */
static JINJA_CMETA_STATUS jinja_call_input_append(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_CALL_INPUT *input, const JINJA_CMETA_VALUE *value, const vstr *keyword) {
  if (keyword != NULL) {
    for (size_t i = input->positional; i < input->count; ++i)
      if (input->keywords[i].len == keyword->len &&
          (keyword->len == 0u || memcmp(input->keywords[i].data, keyword->data, keyword->len) == 0)) {
        if (!input->merge_expanded_keywords) return JINJA_CMETA_ERR_RENDER;
        input->values[i] = *value;
        return JINJA_CMETA_OK;
      }
  }
  if (input->count == JINJA_CMETA_MAX_COMPILED_EXPRESSIONS ||
      (input->expanded && provider->shared.call_argument_count == JINJA_CMETA_MAX_COMPILED_EXPRESSIONS))
    return JINJA_CMETA_ERR_CAPACITY;
  input->values[input->count] = *value;
  input->keywords[input->count] = keyword == NULL ? (vstr){0} : *keyword;
  ++input->count;
  if (keyword == NULL) ++input->positional;
  if (input->expanded) ++provider->shared.call_argument_count;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_expand_call_argument(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_CALL_INPUT *input,
    const JINJA_CMETA_COLLECTION_ITEM *item, JINJA_CMETA_VALUE *argument) {
  if (item->expansion == JINJA_CMETA_EXPAND_NONE)
    return jinja_call_input_append(provider, input, argument, item->keyword.len == 0u ? NULL : &item->keyword);
  if (item->expansion == JINJA_CMETA_EXPAND_POSITIONAL) {
    JINJA_CMETA_VALUE sequence;
    JINJA_CMETA_STATUS status = jinja_materialize_list(provider, argument, &sequence);
    if (status != JINJA_CMETA_OK) return status;
    for (size_t i = 0u; i < sequence.collection_item_count; ++i) {
      status = jinja_call_input_append(provider, input, &sequence.collection_values[i], NULL);
      if (status != JINJA_CMETA_OK) return status;
    }
    return JINJA_CMETA_OK;
  }
  if (item->expansion != JINJA_CMETA_EXPAND_KEYWORD || argument->kind != JINJA_CMETA_VALUE_DICT)
    return JINJA_CMETA_ERR_RENDER;
  for (size_t i = 0u; i < argument->collection_item_count; ++i) {
    JINJA_CMETA_VALUE key, value;
    int first = 0, found = 0;
    JINJA_CMETA_STATUS status = jinja_dict_entry_is_first(&provider->shared.semantics, argument, i, 0u, &first);
    if (status != JINJA_CMETA_OK) return status;
    if (!first) continue;
    status = jinja_dict_entry_value(&provider->shared.semantics, argument, i, 0u, &key, &value);
    if (status != JINJA_CMETA_OK) return status;
    status = jinja_dict_lookup(&provider->shared.semantics, argument, &key, 0u, &value, &found);
    if (status != JINJA_CMETA_OK) return status;
    if (!found) return JINJA_CMETA_ERR_RENDER;
    if (!jinja_value_is_string(&key)) return JINJA_CMETA_ERR_RENDER;
    JINJA_CMETA_SCALAR scalar = {0};
    status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, &key, &scalar);
    if (status != JINJA_CMETA_OK) return status;
    vstr keyword = vstr_from_buf((const char *)scalar.data, scalar.size);
    if (vstr_utf8_invalid_offset(keyword) != SIZE_MAX) return JINJA_CMETA_ERR_METADATA;
    status = jinja_call_input_append(provider, input, &value, &keyword);
    if (status != JINJA_CMETA_OK) return status;
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_collect_call_input(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, const JINJA_CMETA_EXPRESSION_NODE *expression,
    size_t index, size_t depth, JINJA_CMETA_VALUE *arguments, JINJA_CMETA_CALL_INPUT *input) {
  input->merge_expanded_keywords = expression->merge_expanded_keywords;
  JINJA_CMETA_CLOSURE *caller = provider->caller_expression == index ? provider->caller : NULL;
  input->expanded = caller != NULL;
  for (size_t i = 0u; i < expression->collection_item_count; ++i)
    input->expanded |= provider->instance->templ->collection_items[expression->first_collection_item + i].expansion != JINJA_CMETA_EXPAND_NONE;
  input->values = input->expanded ? provider->shared.call_arguments + provider->shared.call_argument_count : arguments;
  /* Python groups positional and starred operands ahead of keywords even when the source
   * writes a keyword before *. Expansion failures precede keyword evaluation. */
  for (int keywords = 0; keywords <= 1; ++keywords) {
    for (size_t i = 0u; i < expression->collection_item_count; ++i) {
      const JINJA_CMETA_COLLECTION_ITEM *item = &provider->instance->templ->collection_items[expression->first_collection_item + i];
      int is_keyword = item->expansion == JINJA_CMETA_EXPAND_KEYWORD || item->keyword.len != 0u;
      if (is_keyword != keywords) continue;
      if (caller != NULL && item->expansion == JINJA_CMETA_EXPAND_KEYWORD) {
        const vstr keyword = vstr_from_cstr("caller");
        JINJA_CMETA_VALUE injected = {.kind = JINJA_CMETA_VALUE_CALLABLE,
            .callable = {.kind = JINJA_CMETA_EXPRESSION_MACRO, .closure = caller}};
        JINJA_CMETA_STATUS status = jinja_call_input_append(provider, input, &injected, &keyword);
        if (status != JINJA_CMETA_OK) return status;
        caller = NULL;
      }
      if (item->value_node >= index) return JINJA_CMETA_ERR_RENDER;
      JINJA_CMETA_STATUS status = jinja_expression_value(provider, context, item->value_node, depth + 1u, &arguments[i]);
      if (status != JINJA_CMETA_OK) return status;
      status = jinja_expand_call_argument(provider, input, item, &arguments[i]);
      if (status != JINJA_CMETA_OK) return status;
    }
  }
  if (caller != NULL) {
    const vstr keyword = vstr_from_cstr("caller");
    JINJA_CMETA_VALUE injected = {.kind = JINJA_CMETA_VALUE_CALLABLE,
        .callable = {.kind = JINJA_CMETA_EXPRESSION_MACRO, .closure = caller}};
    return jinja_call_input_append(provider, input, &injected, &keyword);
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_build_helper(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_EXPRESSION_KIND kind, const JINJA_CMETA_CALL_INPUT *input, JINJA_CMETA_VALUE *result) {
  static const char default_separator[] = ", ";
  const int cycle = kind == JINJA_CMETA_EXPRESSION_CYCLER;
  if (cycle ? input->count == 0u || input->positional != input->count
            : input->count > 1u || (input->count != input->positional &&
                !vstr_eq(input->keywords[0], vstr_from_cstr("sep"))))
    return JINJA_CMETA_ERR_RENDER;
  if (provider->shared.helper_count == provider->shared.semantics.node_capacity) return JINJA_CMETA_ERR_CAPACITY;
  JINJA_CMETA_VALUE value = {.kind = JINJA_CMETA_VALUE_STRING,
      .identity = {.source = default_separator},
      .string = {default_separator, sizeof(default_separator) - 1u}};
  if (cycle) {
    const size_t offset = provider->shared.collection_value_count;
    if (input->count > jinja_value_slot_limit(provider) - offset) return JINJA_CMETA_ERR_CAPACITY;
    JINJA_CMETA_STATUS status = jinja_ensure_collection_storage(provider, input->count);
    if (status != JINJA_CMETA_OK) return status;
    value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_TUPLE,
        .collection_values = jinja_cmeta_values_at(&provider->shared.values, offset), .collection_item_count = input->count};
    status = jinja_value_identify(provider, &value);
    if (status != JINJA_CMETA_OK) return status;
    memcpy(jinja_cmeta_values_at(&provider->shared.values, offset), input->values, input->count * sizeof(*input->values));
  } else if (input->count != 0u) value = input->values[0];
  JINJA_CMETA_HELPER *helper = (JINJA_CMETA_HELPER *)jinja_provider_zero(provider, 1u, sizeof(*helper));
  if (helper == NULL) return provider->shared.status;
  helper->value = value;
  helper->next = provider->shared.helpers;
  provider->shared.helpers = helper;
  ++provider->shared.helper_count;
  if (cycle) provider->shared.collection_value_count += input->count;
  *result = (JINJA_CMETA_VALUE){.kind = cycle ? JINJA_CMETA_VALUE_CYCLER : JINJA_CMETA_VALUE_JOINER,
      .helper = helper};
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_call_helper(JINJA_CMETA_HELPER *helper,
    JINJA_CMETA_EXPRESSION_KIND method, const JINJA_CMETA_CALL_INPUT *input, JINJA_CMETA_VALUE *result) {
  if (input->count != 0u) return JINJA_CMETA_ERR_RENDER;
  if (method == JINJA_CMETA_EXPRESSION_CYCLER_NEXT) {
    *result = helper->value.collection_values[helper->position];
    helper->position = (helper->position + 1u) % helper->value.collection_item_count;
  } else if (method == JINJA_CMETA_EXPRESSION_CYCLER_RESET) {
    helper->position = 0u;
    *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_NONE};
  } else {
    *result = helper->position == 0u
        ? (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING, .string = {"", 0u}} : helper->value;
    helper->position = 1u;
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_host_call_value(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *source, JINJA_CMETA_CALL_VALUE *destination) {
  JINJA_CMETA_SCALAR scalar;
  JINJA_CMETA_STATUS status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, source, &scalar);
  if (status != JINJA_CMETA_OK) return status;
  *destination = (JINJA_CMETA_CALL_VALUE){0};
  switch (scalar.kind) {
  case JINJA_CMETA_SCALAR_UNDEFINED:
    destination->kind = JINJA_CMETA_CALL_VALUE_UNDEFINED;
    break;
  case JINJA_CMETA_SCALAR_NONE:
    destination->kind = JINJA_CMETA_CALL_VALUE_NONE;
    break;
  case JINJA_CMETA_SCALAR_BOOL:
    destination->kind = JINJA_CMETA_CALL_VALUE_BOOL;
    destination->boolean = scalar.boolean;
    break;
  case JINJA_CMETA_SCALAR_SINT:
    destination->kind = JINJA_CMETA_CALL_VALUE_INTEGER;
    destination->integer = scalar.sint;
    break;
  case JINJA_CMETA_SCALAR_UINT:
    if (scalar.uint > (uint64_t)INT64_MAX) return JINJA_CMETA_ERR_CAPACITY;
    destination->kind = JINJA_CMETA_CALL_VALUE_INTEGER;
    destination->integer = (int64_t)scalar.uint;
    break;
  case JINJA_CMETA_SCALAR_FLOAT:
    destination->kind = JINJA_CMETA_CALL_VALUE_FLOAT;
    destination->floating = scalar.floating;
    break;
  case JINJA_CMETA_SCALAR_STRING:
    destination->kind = JINJA_CMETA_CALL_VALUE_STRING;
    destination->string = vstr_from_buf((const char *)scalar.data, scalar.size);
    destination->string_safe = jinja_value_is_safe(source);
    break;
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_host_call_argument(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_CALLABLE *callable, const JINJA_CMETA_VALUE *source,
    JINJA_CMETA_CALL_ARGUMENT *destination) {
  destination->descriptor = NULL;
  destination->object = NULL;
  if (source->kind == JINJA_CMETA_VALUE_BORROWED && source->borrowed.desc != NULL) {
    destination->descriptor = source->borrowed.desc;
    destination->object = source->borrowed.object;
    if (callable->generic) {
      destination->value = (JINJA_CMETA_CALL_VALUE){.kind = JINJA_CMETA_CALL_VALUE_UNDEFINED};
      return JINJA_CMETA_OK;
    }
  }
  return jinja_host_call_value(provider, source, &destination->value);
}

JINJA_CMETA_STATUS jinja_invoke_host_function(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_CALLABLE *callable, const JINJA_CMETA_CALL_INPUT *input,
    const JINJA_CMETA_VALUE *leading, JINJA_CMETA_VALUE *value) {
  const size_t leading_count = leading != NULL ? 1u : 0u;
  const size_t total_count = input->count > SIZE_MAX - leading_count
      ? SIZE_MAX : input->count + leading_count;
  const size_t total_positional = input->positional > SIZE_MAX - leading_count
      ? SIZE_MAX : input->positional + leading_count;
  const size_t keyword_count = input->count - input->positional;
  JINJA_CMETA_CALL_ARGUMENT *arguments = NULL;
  JINJA_CMETA_CALL_RESULT result = {0};
  JINJA_CMETA_STATUS status;
  if (callable == NULL || callable->invoke == NULL || total_positional < callable->min_positional ||
      total_positional > callable->max_positional || keyword_count > callable->max_keywords ||
      total_count == SIZE_MAX)
    return JINJA_CMETA_ERR_RENDER;
  if (total_count != 0u) {
    arguments = (JINJA_CMETA_CALL_ARGUMENT *)jinja_provider_allocate(provider,
        total_count, sizeof(*arguments));
    if (arguments == NULL) return provider->shared.status;
  }
  if (leading != NULL) {
    arguments[0].name = vstr_from_cstr("");
    status = jinja_host_call_argument(provider, callable, leading, &arguments[0]);
    if (status != JINJA_CMETA_OK) {
      jinja_cmeta_memory_drop(arguments);
      return status;
    }
  }
  for (size_t i = 0u; i < input->count; ++i) {
    const size_t argument = i + leading_count;
    arguments[argument].name = i < input->positional ? vstr_from_cstr("") : input->keywords[i];
    status = jinja_host_call_argument(provider, callable, &input->values[i], &arguments[argument]);
    if (status != JINJA_CMETA_OK) {
      jinja_cmeta_memory_drop(arguments);
      return status;
    }
  }
  const JINJA_CMETA_CALL_CONTEXT context = {
      callable->name, arguments, total_count, total_positional};
  status = callable->invoke(callable->userdata, &context, &result);
  if (status != JINJA_CMETA_OK) {
    jinja_cmeta_memory_drop(arguments);
    jinja_cmeta_error_set(provider->shared.error, status, *provider->shared.error_offset,
        "registered function callback failed");
    jinja_cmeta_error_name(provider->shared.error, callable->name);
    return status;
  }
  switch (result.value.kind) {
  case JINJA_CMETA_CALL_VALUE_UNDEFINED:
    *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
    break;
  case JINJA_CMETA_CALL_VALUE_NONE:
    *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_NONE};
    break;
  case JINJA_CMETA_CALL_VALUE_BOOL:
    *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_BOOL, .boolean = result.value.boolean};
    break;
  case JINJA_CMETA_CALL_VALUE_INTEGER:
    *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_INTEGER, .integer = result.value.integer};
    break;
  case JINJA_CMETA_CALL_VALUE_FLOAT:
    *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_FLOAT, .floating = result.value.floating};
    break;
  case JINJA_CMETA_CALL_VALUE_STRING: {
    const size_t offset = provider->shared.slice_byte_count;
    if (!vstr_is_valid(result.value.string) || vstr_utf8_invalid_offset(result.value.string) != VSTR_NPOS) {
      jinja_cmeta_memory_drop(arguments);
      return JINJA_CMETA_ERR_METADATA;
    }
    if (jinja_concat_write(result.value.string.data, result.value.string.len, provider) != 0) {
      jinja_cmeta_memory_drop(arguments);
      return provider->shared.status;
    }
    *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
        .string_safe = result.value.string_safe,
        .string = result.value.string.len == 0u ? vstr_from_cstr("")
            : vstr_from_buf(provider->shared.slice_bytes + offset, result.value.string.len)};
    break;
  }
  default:
    jinja_cmeta_memory_drop(arguments);
    return JINJA_CMETA_ERR_METADATA;
  }
  jinja_cmeta_memory_drop(arguments);
  return JINJA_CMETA_OK;
}


static JINJA_CMETA_STATUS jinja_invoke_callable(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, const JINJA_CMETA_EXPRESSION_NODE *expression,
    size_t index, size_t depth, JINJA_CMETA_VALUE *value, JINJA_CMETA_VALUE *arguments) {
  JINJA_CMETA_VALUE *target = arguments++;
  JINJA_CMETA_CALL_INPUT input = {0};
  JINJA_CMETA_STATUS status;
  if (expression->left_node >= index || expression->collection_item_count > JINJA_CMETA_MAX_COMPILED_EXPRESSIONS ||
      expression->first_collection_item > provider->instance->templ->collection_item_count ||
      expression->collection_item_count > provider->instance->templ->collection_item_count - expression->first_collection_item)
    return JINJA_CMETA_ERR_RENDER;
  status = jinja_expression_value(provider, context, expression->left_node, depth + 1u, target);
  if (status != JINJA_CMETA_OK) return status;
  status = jinja_collect_call_input(provider, context, expression, index, depth, arguments, &input);
  if (status != JINJA_CMETA_OK) return status;
  if (target->kind == JINJA_CMETA_VALUE_LOOP)
    return jinja_invoke_loop(provider, target->loop, &input, value);
  if (target->kind == JINJA_CMETA_VALUE_JOINER)
    return jinja_call_helper(target->helper, JINJA_CMETA_EXPRESSION_JOINER_CALL, &input, value);
  if (target->kind != JINJA_CMETA_VALUE_CALLABLE) return JINJA_CMETA_ERR_RENDER;
  if (target->callable.kind == 0)
    return jinja_invoke_host_function(provider, target->callable.host, &input, NULL, value);
  switch (target->callable.kind) {
  case JINJA_CMETA_EXPRESSION_CYCLER:
  case JINJA_CMETA_EXPRESSION_JOINER:
    return jinja_build_helper(provider, target->callable.kind, &input, value);
  case JINJA_CMETA_EXPRESSION_CYCLER_NEXT:
  case JINJA_CMETA_EXPRESSION_CYCLER_RESET:
  case JINJA_CMETA_EXPRESSION_JOINER_CALL:
    return jinja_call_helper(target->callable.helper, target->callable.kind, &input, value);
  case JINJA_CMETA_EXPRESSION_LOOP_CYCLE:
  case JINJA_CMETA_EXPRESSION_LOOP_CHANGED:
    return jinja_call_loop_method(provider, target->callable.loop, target->callable.kind, &input, depth, value);
  case JINJA_CMETA_EXPRESSION_MACRO:
  case JINJA_CMETA_EXPRESSION_BLOCK:
    return jinja_invoke_function(provider, target->callable.closure, &input, value);
  case JINJA_CMETA_EXPRESSION_DICT_CALL:
  case JINJA_CMETA_EXPRESSION_NAMESPACE:
    if (input.positional > 1u) return JINJA_CMETA_ERR_RENDER;
    return jinja_build_mapping(provider, input.keywords, input.count,
        target->callable.kind, input.positional, value, input.values);
  case JINJA_CMETA_EXPRESSION_RANGE:
    if (input.positional != input.count) return JINJA_CMETA_ERR_RENDER;
    return jinja_build_range(provider, input.values, input.positional, value);
  case JINJA_CMETA_EXPRESSION_RANGE_COUNT:
  case JINJA_CMETA_EXPRESSION_RANGE_INDEX:
    if (input.positional != 1u || input.positional != input.count) return JINJA_CMETA_ERR_RENDER;
    return jinja_call_range_method(provider, target, &input.values[0], value);
  default: return JINJA_CMETA_ERR_RENDER;
  }
}

static JINJA_CMETA_STATUS jinja_evaluate_filter(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, const JINJA_CMETA_EXPRESSION_NODE *expression,
    size_t index, size_t depth, JINJA_CMETA_VALUE *value, JINJA_CMETA_VALUE *workspace) {
  JINJA_CMETA_VALUE *operand = workspace;
  JINJA_CMETA_VALUE *arguments = workspace + 1u;
  JINJA_CMETA_STATUS status;
  JINJA_CMETA_CALL_INPUT input = {0};
  if (expression->left_node >= index ||
      expression->first_collection_item > provider->instance->templ->collection_item_count ||
      expression->collection_item_count >
          provider->instance->templ->collection_item_count - expression->first_collection_item)
    return JINJA_CMETA_ERR_RENDER;
  status = jinja_expression_value(provider, context, expression->left_node, depth + 1u, operand);
  if (status != JINJA_CMETA_OK) return status;
  status = jinja_collect_call_input(provider, context, expression, index, depth, arguments, &input);
  if (status != JINJA_CMETA_OK) return status;
  return jinja_apply_filter(provider, context, expression->kind, expression->path,
      operand, &input, value);
}

static JINJA_CMETA_STATUS jinja_evaluate_test(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, const JINJA_CMETA_EXPRESSION_NODE *expression,
    size_t index, size_t depth, JINJA_CMETA_VALUE *value, JINJA_CMETA_VALUE *arguments) {
  JINJA_CMETA_VALUE *operand = arguments++;
  JINJA_CMETA_CALL_INPUT input = {0};
  if (expression->left_node >= index ||
      expression->first_collection_item > provider->instance->templ->collection_item_count ||
      expression->collection_item_count > provider->instance->templ->collection_item_count - expression->first_collection_item)
    return JINJA_CMETA_ERR_RENDER;
  JINJA_CMETA_STATUS status = jinja_expression_value(provider, context, expression->left_node, depth + 1u, operand);
  if (status != JINJA_CMETA_OK) return status;
  status = jinja_collect_call_input(provider, context, expression, index, depth, arguments, &input);
  if (status != JINJA_CMETA_OK) return status;
  return jinja_apply_test(provider, expression->test, expression->path,
      operand, &input, depth, value);
}

static JINJA_CMETA_STATUS jinja_evaluate_buffered_call(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, const JINJA_CMETA_EXPRESSION_NODE *expression,
    size_t index, size_t depth, JINJA_CMETA_VALUE *value, int filter) {
  const size_t saved_count = provider->shared.call_argument_count;
  const size_t operand_count = filter || expression->kind == JINJA_CMETA_EXPRESSION_CALL ||
      expression->kind == JINJA_CMETA_EXPRESSION_TEST ? 1u : 0u;
  if (saved_count > JINJA_CMETA_MAX_COMPILED_EXPRESSIONS ||
      operand_count > JINJA_CMETA_MAX_COMPILED_EXPRESSIONS - saved_count ||
      expression->collection_item_count > JINJA_CMETA_MAX_COMPILED_EXPRESSIONS - saved_count - operand_count)
    return JINJA_CMETA_ERR_CAPACITY;
  /* Argument snapshots are render-owned, fixed-capacity and reclaimed LIFO.
   * Re-entry must not reserve a maximum-size C stack array per call. */
  if (provider->shared.call_arguments == NULL) {
    provider->shared.call_arguments = (JINJA_CMETA_VALUE *)jinja_provider_zero(provider, 
        JINJA_CMETA_MAX_COMPILED_EXPRESSIONS, sizeof(*provider->shared.call_arguments));
    if (provider->shared.call_arguments == NULL) return provider->shared.status;
  }
  JINJA_CMETA_VALUE *arguments = provider->shared.call_arguments + saved_count;
  provider->shared.call_argument_count += expression->collection_item_count + operand_count;
  JINJA_CMETA_STATUS status = filter
      ? jinja_evaluate_filter(provider, context, expression, index, depth, value, arguments)
      : expression->kind == JINJA_CMETA_EXPRESSION_CALL
      ? jinja_invoke_callable(provider, context, expression, index, depth, value, arguments)
      : expression->kind == JINJA_CMETA_EXPRESSION_LOOP_RECURSE
      ? jinja_evaluate_recursive_loop(provider, context, expression, index, depth, value, arguments)
      : expression->kind == JINJA_CMETA_EXPRESSION_TEST
      ? jinja_evaluate_test(provider, context, expression, index, depth, value, arguments)
      : jinja_evaluate_loop_call(provider, context, expression, index, depth, value, arguments);
  provider->shared.call_argument_count = saved_count;
  return status;
}

static JINJA_CMETA_STATUS jinja_expression_value_impl(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, size_t index, size_t depth, JINJA_CMETA_VALUE *value);

static JINJA_CMETA_STATUS jinja_expression_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, size_t index, size_t depth, JINJA_CMETA_VALUE *value) {
  if (provider == NULL || context == NULL || value == NULL || provider->instance->templ == NULL ||
      provider->instance->templ->expressions == NULL || index >= provider->instance->templ->expression_count ||
      depth >= provider->instance->templ->expression_count)
    return JINJA_CMETA_ERR_RENDER;
  /* A recursive loop re-enters expression evaluation with a new local depth.
   * Keep one budget for all live expressions in this render instead. */
  if (provider->shared.active_expression_depth == JINJA_CMETA_MAX_COMPILED_EXPRESSIONS)
    return JINJA_CMETA_ERR_CAPACITY;
  ++provider->shared.active_expression_depth;
  const JINJA_CMETA_EXPRESSION_NODE *expression = &provider->instance->templ->expressions[index];
  JINJA_CMETA_STATUS status;
  memset(value, 0, sizeof(*value));
  switch (expression->kind) {
  case JINJA_CMETA_EXPRESSION_CALL:
  case JINJA_CMETA_EXPRESSION_TEST:
  case JINJA_CMETA_EXPRESSION_LOOP_CYCLE:
  case JINJA_CMETA_EXPRESSION_LOOP_CHANGED:
  case JINJA_CMETA_EXPRESSION_LOOP_RECURSE:
    status = jinja_evaluate_buffered_call(provider, context, expression, index, depth, value, 0);
    break;
  case JINJA_CMETA_EXPRESSION_DEFAULT:
  case JINJA_CMETA_EXPRESSION_ABS:
  case JINJA_CMETA_EXPRESSION_TO_STRING:
  case JINJA_CMETA_EXPRESSION_UPPER:
  case JINJA_CMETA_EXPRESSION_LOWER:
  case JINJA_CMETA_EXPRESSION_CAPITALIZE:
  case JINJA_CMETA_EXPRESSION_TITLE:
  case JINJA_CMETA_EXPRESSION_SAFE:
  case JINJA_CMETA_EXPRESSION_ESCAPE:
  case JINJA_CMETA_EXPRESSION_FORCEESCAPE:
  case JINJA_CMETA_EXPRESSION_TRIM:
  case JINJA_CMETA_EXPRESSION_CENTER:
  case JINJA_CMETA_EXPRESSION_INDENT:
  case JINJA_CMETA_EXPRESSION_TRUNCATE:
  case JINJA_CMETA_EXPRESSION_TO_INT:
  case JINJA_CMETA_EXPRESSION_TO_FLOAT:
  case JINJA_CMETA_EXPRESSION_ROUND:
  case JINJA_CMETA_EXPRESSION_FILESIZEFORMAT:
  case JINJA_CMETA_EXPRESSION_FORMAT:
  case JINJA_CMETA_EXPRESSION_WORDCOUNT:
  case JINJA_CMETA_EXPRESSION_WORDWRAP:
  case JINJA_CMETA_EXPRESSION_URLENCODE:
  case JINJA_CMETA_EXPRESSION_XMLATTR:
  case JINJA_CMETA_EXPRESSION_REVERSE:
  case JINJA_CMETA_EXPRESSION_BATCH:
  case JINJA_CMETA_EXPRESSION_SLICE_FILTER:
  case JINJA_CMETA_EXPRESSION_SUM:
  case JINJA_CMETA_EXPRESSION_MIN:
  case JINJA_CMETA_EXPRESSION_MAX:
  case JINJA_CMETA_EXPRESSION_SORT:
  case JINJA_CMETA_EXPRESSION_DICTSORT:
  case JINJA_CMETA_EXPRESSION_UNIQUE:
  case JINJA_CMETA_EXPRESSION_GROUPBY:
  case JINJA_CMETA_EXPRESSION_PPRINT:
  case JINJA_CMETA_EXPRESSION_RANDOM:
  case JINJA_CMETA_EXPRESSION_STRIPTAGS:
  case JINJA_CMETA_EXPRESSION_URLIZE:
  case JINJA_CMETA_EXPRESSION_TOJSON:
  case JINJA_CMETA_EXPRESSION_JOIN:
  case JINJA_CMETA_EXPRESSION_ATTR:
  case JINJA_CMETA_EXPRESSION_REPLACE:
  case JINJA_CMETA_EXPRESSION_MAP:
  case JINJA_CMETA_EXPRESSION_SELECT:
  case JINJA_CMETA_EXPRESSION_REJECT:
  case JINJA_CMETA_EXPRESSION_SELECTATTR:
  case JINJA_CMETA_EXPRESSION_REJECTATTR:
  case JINJA_CMETA_EXPRESSION_TO_LIST:
  case JINJA_CMETA_EXPRESSION_ITEMS:
  case JINJA_CMETA_EXPRESSION_FIRST:
  case JINJA_CMETA_EXPRESSION_LAST:
  case JINJA_CMETA_EXPRESSION_LENGTH:
  case JINJA_CMETA_EXPRESSION_HOST_FILTER:
    status = jinja_evaluate_buffered_call(provider, context, expression, index, depth, value, 1);
    break;
  default:
    status = jinja_expression_value_impl(provider, context, index, depth, value);
    break;
  }
  if (status == JINJA_CMETA_OK && (expression->unary_not_count != 0u || expression->force_boolean)) {
    int truthy;
    status = jinja_value_truthy(provider, value, &truthy);
    if (status == JINJA_CMETA_OK) {
      value->kind = JINJA_CMETA_VALUE_BOOL;
      value->boolean = (expression->unary_not_count & 1u) != 0u ? !truthy : truthy != 0;
      value->identity = (JINJA_CMETA_IDENTITY){0};
    }
  }
  --provider->shared.active_expression_depth;
  if (status == JINJA_CMETA_OK) status = jinja_value_identify(provider, value);
  return status;
}

static JINJA_CMETA_STATUS jinja_expression_value_impl(JINJA_CMETA_PROVIDER *provider,
                                                 JINJA_CMETA_NODE *context, size_t index,
                                                 size_t depth, JINJA_CMETA_VALUE *value) {
  /* Only one expression kind is active in a frame. Sharing its scratch values
   * keeps recursive template calls from multiplying disjoint ASan stack slots. */
  union {
    struct { JINJA_CMETA_VALUE base, key; } lookup;
    struct { JINJA_CMETA_VALUE operand; } unary;
    struct { JINJA_CMETA_VALUE left_value, right_value; } binary;
    struct { JINJA_CMETA_VALUE left, right; } comparison;
    struct { JINJA_CMETA_VALUE previous, current; } chain;
    struct { JINJA_CMETA_VALUE test; } conditional;
    struct { JINJA_CMETA_VALUE left; } logical;
  } scratch;
  const JINJA_CMETA_EXPRESSION_NODE *expression;
  JINJA_CMETA_STATUS status = JINJA_CMETA_OK;

  if (provider == NULL || context == NULL || value == NULL || provider->instance->templ == NULL ||
      provider->instance->templ->expressions == NULL || index >= provider->instance->templ->expression_count ||
      depth >= provider->instance->templ->expression_count)
    return JINJA_CMETA_ERR_RENDER;
  *value = (JINJA_CMETA_VALUE){0};
  expression = &provider->instance->templ->expressions[index];

  switch (expression->kind) {
  case JINJA_CMETA_EXPRESSION_CAPTURE:
    if (!provider->capture_value_active) return JINJA_CMETA_ERR_RENDER;
    *value = provider->capture_value;
    break;
  case JINJA_CMETA_EXPRESSION_BOOL:
    value->kind = JINJA_CMETA_VALUE_BOOL;
    value->boolean = expression->boolean != 0;
    break;
  case JINJA_CMETA_EXPRESSION_INTEGER:
    value->kind = JINJA_CMETA_VALUE_INTEGER;
    value->integer = expression->integer;
    value->identity.source = expression;
    break;
  case JINJA_CMETA_EXPRESSION_FLOAT:
    value->kind = JINJA_CMETA_VALUE_FLOAT;
    value->floating = expression->floating;
    value->identity.source = expression;
    break;
  case JINJA_CMETA_EXPRESSION_STRING:
    value->kind = JINJA_CMETA_VALUE_STRING;
    value->string = expression->string;
    value->identity.source = expression;
    break;
  case JINJA_CMETA_EXPRESSION_NONE:
    value->kind = JINJA_CMETA_VALUE_NONE;
    break;
  case JINJA_CMETA_EXPRESSION_LIST:
  case JINJA_CMETA_EXPRESSION_TUPLE:
  case JINJA_CMETA_EXPRESSION_DICT:
    status = jinja_evaluate_collection(provider, context, expression, depth, value);
    if (status != JINJA_CMETA_OK) return status;
    break;
  case JINJA_CMETA_EXPRESSION_PATH: {
    status = jinja_resolve_value_path(provider, context, expression->path, value);
    if (status != JINJA_CMETA_OK) return status;
    break;
  }
  case JINJA_CMETA_EXPRESSION_SLICE_LOOKUP:
  case JINJA_CMETA_EXPRESSION_CONCAT:
  case JINJA_CMETA_EXPRESSION_ITEM_LOOKUP: {

    if (expression->left_node >= index || expression->right_node >= index)
      return JINJA_CMETA_ERR_RENDER;
    status = jinja_expression_value(provider, context, expression->left_node, depth + 1u, &scratch.lookup.base);
    if (status == JINJA_CMETA_OK)
      status = jinja_expression_value(provider, context, expression->right_node, depth + 1u, &scratch.lookup.key);
    if (status == JINJA_CMETA_OK) {
      if (expression->kind == JINJA_CMETA_EXPRESSION_SLICE_LOOKUP)
        status = jinja_slice_value(provider, &scratch.lookup.base, &scratch.lookup.key, depth + 1u, value);
      else if (expression->kind == JINJA_CMETA_EXPRESSION_CONCAT)
        status = provider->autoescape ? jinja_markup_concat(provider, &scratch.lookup.base, &scratch.lookup.key, value)
                                      : jinja_concat_values(provider, &scratch.lookup.base, &scratch.lookup.key, value);
      else status = jinja_lookup_item(provider, &scratch.lookup.base, &scratch.lookup.key, depth + 1u, value);
    }
    if (status != JINJA_CMETA_OK) return status;
    break;
  }
  case JINJA_CMETA_EXPRESSION_ATTRIBUTE_LOOKUP: {

    if (expression->left_node >= index || !vstr_is_valid(expression->path) ||
        expression->path.len == 0u)
      return JINJA_CMETA_ERR_RENDER;
    status = jinja_expression_value(provider, context, expression->left_node, depth + 1u, &scratch.lookup.base);
    scratch.lookup.key = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING, .string = expression->path};
    if (status == JINJA_CMETA_OK)
      status = jinja_lookup_item(provider, &scratch.lookup.base, &scratch.lookup.key, depth + 1u, value);
    if (status != JINJA_CMETA_OK) return status;
    break;
  }
  case JINJA_CMETA_EXPRESSION_UNARY_ARITHMETIC: {
    JINJA_CMETA_NUMBER number;
    JINJA_CMETA_NUMBER unused = {0};
    JINJA_CMETA_NUMBER result = {0};

    if (expression->left_node >= index) return JINJA_CMETA_ERR_RENDER;
    status = jinja_expression_value(provider, context, expression->left_node, depth + 1u, &scratch.unary.operand);
    if (status == JINJA_CMETA_OK) status = jinja_number_from_value(provider->shared.semantics.max_string_bytes, &scratch.unary.operand, &number);
    if (status == JINJA_CMETA_OK)
      status = jinja_evaluate_number_arithmetic(expression->arithmetic, &number, &unused, &result);
    if (status != JINJA_CMETA_OK) return status;
    if (expression->arithmetic == JINJA_CMETA_ARITHMETIC_POSITIVE &&
        scratch.unary.operand.kind != JINJA_CMETA_VALUE_BOOL &&
        !(scratch.unary.operand.kind == JINJA_CMETA_VALUE_BORROWED &&
          scratch.unary.operand.borrowed.desc->kind == CMETA_DATA_BOOL)) {
      *value = scratch.unary.operand;
      break;
    }
    if (result.kind == JINJA_CMETA_NUMBER_FLOAT) {
      value->kind = JINJA_CMETA_VALUE_FLOAT;
      value->floating = result.floating;
    } else {
      value->kind = JINJA_CMETA_VALUE_INTEGER;
      value->integer = result.integer;
    }
    break;
  }
  case JINJA_CMETA_EXPRESSION_BINARY_ARITHMETIC: {
    JINJA_CMETA_NUMBER left;
    JINJA_CMETA_NUMBER right;
    JINJA_CMETA_NUMBER result = {0};

    if (expression->left_node >= index || expression->right_node >= index)
      return JINJA_CMETA_ERR_RENDER;
    status =
        jinja_expression_value(provider, context, expression->left_node, depth + 1u, &scratch.binary.left_value);
    if (status == JINJA_CMETA_OK)
      status = jinja_expression_value(provider, context, expression->right_node, depth + 1u,
                                      &scratch.binary.right_value);
    if (status != JINJA_CMETA_OK) return status;
    if (expression->arithmetic == JINJA_CMETA_ARITHMETIC_MODULO &&
        jinja_value_is_string(&scratch.binary.left_value)) {
      status = jinja_format_value(provider, &scratch.binary.left_value, &scratch.binary.right_value, value);
      if (status != JINJA_CMETA_OK) return status;
      break;
    }
    if (expression->arithmetic == JINJA_CMETA_ARITHMETIC_MULTIPLY &&
        (jinja_value_is_string(&scratch.binary.left_value) || jinja_value_is_string(&scratch.binary.right_value))) {
      const int string_on_left = jinja_value_is_string(&scratch.binary.left_value);
      status = jinja_repeat_string(provider, string_on_left ? &scratch.binary.left_value : &scratch.binary.right_value,
                                   string_on_left ? &scratch.binary.right_value : &scratch.binary.left_value, value);
      if (status != JINJA_CMETA_OK) return status;
      break;
    }
    if (expression->arithmetic == JINJA_CMETA_ARITHMETIC_MULTIPLY &&
        (jinja_value_is_collection(scratch.binary.left_value.kind) ||
         jinja_value_is_collection(scratch.binary.right_value.kind))) {
      const int sequence_on_left = jinja_value_is_collection(scratch.binary.left_value.kind);
      status = jinja_repeat_collection(provider, sequence_on_left ? &scratch.binary.left_value : &scratch.binary.right_value,
                                       sequence_on_left ? &scratch.binary.right_value : &scratch.binary.left_value, value);
      if (status != JINJA_CMETA_OK) return status;
      break;
    }
    if (expression->arithmetic == JINJA_CMETA_ARITHMETIC_ADD &&
        jinja_value_is_collection(scratch.binary.left_value.kind)) {
      status = jinja_add_collections(provider, &scratch.binary.left_value, &scratch.binary.right_value, value);
      if (status != JINJA_CMETA_OK) return status;
      break;
    }
    if (expression->arithmetic == JINJA_CMETA_ARITHMETIC_ADD &&
        (scratch.binary.left_value.kind == JINJA_CMETA_VALUE_STRING ||
         (scratch.binary.left_value.kind == JINJA_CMETA_VALUE_BORROWED && scratch.binary.left_value.borrowed.desc != NULL &&
          scratch.binary.left_value.borrowed.desc->kind == CMETA_DATA_STRING))) {
      if (scratch.binary.right_value.kind != JINJA_CMETA_VALUE_STRING &&
          !(scratch.binary.right_value.kind == JINJA_CMETA_VALUE_BORROWED && scratch.binary.right_value.borrowed.desc != NULL &&
            scratch.binary.right_value.borrowed.desc->kind == CMETA_DATA_STRING))
        return JINJA_CMETA_ERR_RENDER;
      status = jinja_markup_concat(provider, &scratch.binary.left_value, &scratch.binary.right_value, value);
      if (status != JINJA_CMETA_OK) return status;
      if (!jinja_value_is_safe(&scratch.binary.left_value) && !jinja_value_is_safe(&scratch.binary.right_value)) {
        JINJA_CMETA_SCALAR left_text = {0}, right_text = {0};
        status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, &scratch.binary.left_value, &left_text);
        if (status == JINJA_CMETA_OK)
          status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, &scratch.binary.right_value, &right_text);
        if (status != JINJA_CMETA_OK) return status;
        if (left_text.size == 0u) value->identity = scratch.binary.right_value.identity;
        else if (right_text.size == 0u) value->identity = scratch.binary.left_value.identity;
      }
      break;
    }
    status = jinja_number_from_value(provider->shared.semantics.max_string_bytes, &scratch.binary.left_value, &left);
    if (status == JINJA_CMETA_OK) status = jinja_number_from_value(provider->shared.semantics.max_string_bytes, &scratch.binary.right_value, &right);
    if (status == JINJA_CMETA_OK)
      status = jinja_evaluate_number_arithmetic(expression->arithmetic, &left, &right, &result);
    if (status != JINJA_CMETA_OK) return status;
    if (result.kind == JINJA_CMETA_NUMBER_FLOAT) {
      value->kind = JINJA_CMETA_VALUE_FLOAT;
      value->floating = result.floating;
    } else {
      value->kind = JINJA_CMETA_VALUE_INTEGER;
      value->integer = result.integer;
    }
    break;
  }
  case JINJA_CMETA_EXPRESSION_COMPARISON: {
    int result = 0;
    status = jinja_value_from_operand(provider, context, &expression->left, &scratch.comparison.left);
    if (status == JINJA_CMETA_OK)
      status = jinja_value_from_operand(provider, context, &expression->right, &scratch.comparison.right);
    if (status == JINJA_CMETA_OK)
      status = jinja_compare_values(&provider->shared.semantics, &scratch.comparison.left, &scratch.comparison.right, expression->comparison,
                                    depth + 1u, &result);
    if (status != JINJA_CMETA_OK) return status;
    value->kind = JINJA_CMETA_VALUE_BOOL;
    value->boolean = result != 0;
    break;
  }
  case JINJA_CMETA_EXPRESSION_NESTED_COMPARISON: {
    int result = 0;

    if (expression->left_node >= index || expression->right_node >= index)
      return JINJA_CMETA_ERR_RENDER;
    status =
        jinja_expression_value(provider, context, expression->left_node, depth + 1u, &scratch.binary.left_value);
    if (status == JINJA_CMETA_OK)
      status = jinja_expression_value(provider, context, expression->right_node, depth + 1u,
                                      &scratch.binary.right_value);
    if (status == JINJA_CMETA_OK)
      status = jinja_compare_values(&provider->shared.semantics, &scratch.binary.left_value, &scratch.binary.right_value, expression->comparison,
                                    depth + 1u, &result);
    if (status != JINJA_CMETA_OK) return status;
    value->kind = JINJA_CMETA_VALUE_BOOL;
    value->boolean = result != 0;
    break;
  }
  case JINJA_CMETA_EXPRESSION_COMPARISON_CHAIN: {
    size_t i;

    if (expression->left_node >= index || provider->instance->templ->comparison_steps == NULL ||
        expression->first_comparison_step > provider->instance->templ->comparison_step_count ||
        expression->comparison_step_count >
            provider->instance->templ->comparison_step_count - expression->first_comparison_step)
      return JINJA_CMETA_ERR_RENDER;
    status =
        jinja_expression_value(provider, context, expression->left_node, depth + 1u, &scratch.chain.previous);
    if (status != JINJA_CMETA_OK) return status;
    for (i = 0u; i < expression->comparison_step_count; ++i) {
      const JINJA_CMETA_COMPARISON_STEP *step =
          &provider->instance->templ->comparison_steps[expression->first_comparison_step + i];
      int result = 0;

      if (step->operand_node >= index) return JINJA_CMETA_ERR_RENDER;
      status = jinja_expression_value(provider, context, step->operand_node, depth + 1u, &scratch.chain.current);
      if (status == JINJA_CMETA_OK)
        status = jinja_compare_values(&provider->shared.semantics, &scratch.chain.previous, &scratch.chain.current, step->comparison, depth + 1u,
                                      &result);
      if (status != JINJA_CMETA_OK) return status;
      if (!result) {
        value->kind = JINJA_CMETA_VALUE_BOOL;
        value->boolean = false;
        break;
      }
      scratch.chain.previous = scratch.chain.current;
    }
    if (i == expression->comparison_step_count) {
      value->kind = JINJA_CMETA_VALUE_BOOL;
      value->boolean = true;
    }
    break;
  }
  case JINJA_CMETA_EXPRESSION_CONDITIONAL: {
    int test_truthy;

    if (expression->left_node >= index || expression->test_node >= index ||
        (expression->has_else && expression->right_node >= index))
      return JINJA_CMETA_ERR_RENDER;
    status = jinja_expression_value(provider, context, expression->test_node, depth + 1u, &scratch.conditional.test);
    if (status != JINJA_CMETA_OK) return status;
    status = jinja_value_truthy(provider, &scratch.conditional.test, &test_truthy);
    if (status != JINJA_CMETA_OK) return status;
    if (test_truthy) {
      status = jinja_expression_value(provider, context, expression->left_node, depth + 1u, value);
    } else if (expression->has_else) {
      status = jinja_expression_value(provider, context, expression->right_node, depth + 1u, value);
    } else {
      value->kind = JINJA_CMETA_VALUE_UNDEFINED;
    }
    if (status != JINJA_CMETA_OK) return status;
    break;
  }
  case JINJA_CMETA_EXPRESSION_LOGICAL_AND:
  case JINJA_CMETA_EXPRESSION_LOGICAL_OR: {
    int left_truthy;
    int select_left;

    if (expression->left_node >= index || expression->right_node >= index)
      return JINJA_CMETA_ERR_RENDER;
    status = jinja_expression_value(provider, context, expression->left_node, depth + 1u, &scratch.logical.left);
    if (status != JINJA_CMETA_OK) return status;
    status = jinja_value_truthy(provider, &scratch.logical.left, &left_truthy);
    if (status != JINJA_CMETA_OK) return status;
    select_left =
        expression->kind == JINJA_CMETA_EXPRESSION_LOGICAL_AND ? !left_truthy : left_truthy;
    if (select_left) {
      *value = scratch.logical.left;
    } else {
      status = jinja_expression_value(provider, context, expression->right_node, depth + 1u, value);
      if (status != JINJA_CMETA_OK) return status;
    }
    break;
  }
  default:
    return JINJA_CMETA_ERR_RENDER;
  }

  return JINJA_CMETA_OK;
}

static void *jinja_provider_value_node_impl(JINJA_CMETA_PROVIDER *provider,
                                       const JINJA_CMETA_VALUE *value, JINJA_CMETA_NODE *context) {
  static const char empty[] = "";
  if (provider == NULL || value == NULL) return NULL;
  switch (value->kind) {
  case JINJA_CMETA_VALUE_MODULE:
  case JINJA_CMETA_VALUE_TEMPLATE: {
    JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
    if (node == NULL) return NULL;
    node->expression_kind = value->kind == JINJA_CMETA_VALUE_MODULE
        ? JINJA_CMETA_EXPRESSION_MODULE : JINJA_CMETA_EXPRESSION_SELF;
    node->template_context = value->template_context;
    node->instance = value->instance;
    node->parent = context;
    return node;
  }
  case JINJA_CMETA_VALUE_MISSING: {
    JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
    if (node == NULL) return NULL;
    node->is_missing = 1;
    node->parent = context;
    return node;
  }
  case JINJA_CMETA_VALUE_LOOP: {
    JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
    if (node == NULL) return NULL;
    node->is_loop_object = 1;
    node->loop_receiver = value->loop;
    node->parent = context;
    return node;
  }
  case JINJA_CMETA_VALUE_CALLABLE: {
    JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
    if (node == NULL) return NULL;
    node->expression_kind = JINJA_CMETA_EXPRESSION_CALL;
    node->callable = value->callable;
    node->parent = context;
    return node;
  }
  case JINJA_CMETA_VALUE_ITERATOR: {
    JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
    if (node == NULL) return NULL;
    node->iterator = value->iterator;
    node->expression_kind = JINJA_CMETA_EXPRESSION_ITEMS;
    node->owned_sequence = (cmeta_data_collection_view){0};
    node->object = &node->owned_sequence;
    node->desc = &cmeta_data_sequence;
    node->parent = context;
    return node;
  }
  case JINJA_CMETA_VALUE_UNDEFINED: {
    JINJA_CMETA_NODE *node = jinja_provider_string_node(provider, vstr_from_buf(empty, 0u), context);
    if (node != NULL) node->is_undefined = 1;
    return node;
  }
  case JINJA_CMETA_VALUE_RANGE: {
    JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
    if (node == NULL) return NULL;
    node->range = value->range;
    node->expression_kind = JINJA_CMETA_EXPRESSION_RANGE;
    node->owned_sequence = (cmeta_data_collection_view){0};
    node->object = &node->owned_sequence;
    node->desc = &cmeta_data_sequence;
    node->parent = context;
    return node;
  }
  case JINJA_CMETA_VALUE_NAMESPACE: {
    JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
    if (node == NULL) return NULL;
    node->namespace_dict = value->namespace_dict;
    node->expression_kind = JINJA_CMETA_EXPRESSION_NAMESPACE;
    node->parent = context;
    return node;
  }
  case JINJA_CMETA_VALUE_CYCLER:
  case JINJA_CMETA_VALUE_JOINER: {
    JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
    if (node == NULL) return NULL;
    node->helper = value->helper;
    node->expression_kind = value->kind == JINJA_CMETA_VALUE_CYCLER
        ? JINJA_CMETA_EXPRESSION_CYCLER : JINJA_CMETA_EXPRESSION_JOINER;
    node->parent = context;
    return node;
  }
  case JINJA_CMETA_VALUE_NONE: {
    JINJA_CMETA_NODE *node = jinja_provider_string_node(provider, vstr_from_buf("None", 4u), context);
    if (node != NULL) node->is_none = 1;
    return node;
  }
  case JINJA_CMETA_VALUE_BOOL:
    return jinja_provider_bool_node(provider, value->boolean, context);
  case JINJA_CMETA_VALUE_INTEGER:
    return jinja_provider_integer_node(provider, value->integer, context);
  case JINJA_CMETA_VALUE_FLOAT:
    return jinja_provider_float_node(provider, value->floating, context);
  case JINJA_CMETA_VALUE_STRING: {
    JINJA_CMETA_NODE *node = jinja_provider_string_node(provider, value->string, context);
    if (node != NULL) node->string_safe = value->string_safe;
    return node;
  }
  case JINJA_CMETA_VALUE_BORROWED:
    if (value->borrowed.desc->kind == CMETA_DATA_BOOL) {
      bool boolean;
      memcpy(&boolean, value->borrowed.object, sizeof(boolean));
      return jinja_provider_bool_node(provider, boolean, context);
    }
    return jinja_provider_node(provider, value->borrowed.object, value->borrowed.desc, context);
  case JINJA_CMETA_VALUE_LIST:
  case JINJA_CMETA_VALUE_TUPLE:
  case JINJA_CMETA_VALUE_DICT:
    return jinja_provider_collection_node(provider, value, context);
  }
  jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
  return NULL;
}


static void *jinja_provider_value_node(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *value, JINJA_CMETA_NODE *context) {
  JINJA_CMETA_NODE *node = jinja_provider_value_node_impl(provider, value, context);
  if (node != NULL) node->value_identity = value->identity;
  return node;
}

static JINJA_CMETA_STATUS jinja_repr_write(JINJA_CMETA_PROVIDER *provider,
                                           int (*out_fn)(const char *, size_t, void *),
                                           void *renderer_data, const char *text, size_t size) {
  if (provider == NULL || out_fn == NULL || (size != 0u && text == NULL))
    return JINJA_CMETA_ERR_RENDER;
  if (size != 0u && out_fn(text, size, renderer_data) != 0) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
    return JINJA_CMETA_ERR_RENDER;
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_dump_string_repr(JINJA_CMETA_PROVIDER *provider, vstr value,
                                                 int (*out_fn)(const char *, size_t, void *),
                                                 void *renderer_data) {
  char quote = '\'';
  size_t chunk_start = 0u;
  size_t i;
  int has_single = 0;
  int has_double = 0;

  if (!vstr_is_valid(value)) return JINJA_CMETA_ERR_RENDER;
  for (i = 0u; i < value.len; ++i) {
    has_single |= value.data[i] == '\'';
    has_double |= value.data[i] == '"';
  }
  if (has_single && !has_double) quote = '"';
  if (jinja_repr_write(provider, out_fn, renderer_data, &quote, 1u) != JINJA_CMETA_OK)
    return JINJA_CMETA_ERR_RENDER;

  for (i = 0u; i < value.len; ++i) {
    const unsigned char byte = (unsigned char)value.data[i];
    const char *escape = NULL;
    size_t escape_size = 0u;
    char escaped_byte[4];

    if (value.data[i] == quote) {
      escaped_byte[0] = '\\';
      escaped_byte[1] = quote;
      escape = escaped_byte;
      escape_size = 2u;
    } else if (value.data[i] == '\\') {
      escape = "\\\\";
      escape_size = 2u;
    } else if (value.data[i] == '\n') {
      escape = "\\n";
      escape_size = 2u;
    } else if (value.data[i] == '\r') {
      escape = "\\r";
      escape_size = 2u;
    } else if (value.data[i] == '\t') {
      escape = "\\t";
      escape_size = 2u;
    } else if (byte < 0x20u || byte == 0x7fu) {
      static const char hexadecimal[] = "0123456789abcdef";
      escaped_byte[0] = '\\';
      escaped_byte[1] = 'x';
      escaped_byte[2] = hexadecimal[byte >> 4u];
      escaped_byte[3] = hexadecimal[byte & 0x0fu];
      escape = escaped_byte;
      escape_size = sizeof(escaped_byte);
    }
    if (escape == NULL) continue;
    if (i != chunk_start &&
        jinja_repr_write(provider, out_fn, renderer_data, value.data + chunk_start,
                         i - chunk_start) != JINJA_CMETA_OK)
      return JINJA_CMETA_ERR_RENDER;
    if (jinja_repr_write(provider, out_fn, renderer_data, escape, escape_size) != JINJA_CMETA_OK)
      return JINJA_CMETA_ERR_RENDER;
    chunk_start = i + 1u;
  }
  if (chunk_start != value.len &&
      jinja_repr_write(provider, out_fn, renderer_data, value.data + chunk_start,
                       value.len - chunk_start) != JINJA_CMETA_OK)
    return JINJA_CMETA_ERR_RENDER;
  return jinja_repr_write(provider, out_fn, renderer_data, &quote, 1u);
}

static JINJA_CMETA_STATUS jinja_dump_value_repr_impl(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *value, size_t depth,
    int (*out_fn)(const char *, size_t, void *), void *renderer_data);

JINJA_CMETA_STATUS jinja_dump_value_repr(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *value, size_t depth,
    int (*out_fn)(const char *, size_t, void *), void *renderer_data) {
  if (provider == NULL || value == NULL || provider->instance->templ == NULL)
    return JINJA_CMETA_ERR_RENDER;
  if (depth >= JINJA_CMETA_MAX_BLOCK_DEPTH) return JINJA_CMETA_ERR_CAPACITY;
  if (!jinja_value_is_container(value->kind) && value->kind != JINJA_CMETA_VALUE_NAMESPACE)
    return jinja_dump_value_repr_impl(provider, value, depth, out_fn, renderer_data);

  /* Only ancestors are recursive: sibling aliases and shallow copies retain
   * their complete repr. Frames borrow live caller values, with O(depth<=64)
   * identity lookup and no state surviving the synchronous output call. */
  size_t active_frames = 0u;
  for (const JINJA_CMETA_REPR_FRAME *ancestor = provider->repr_frame;
       ancestor != NULL; ancestor = ancestor->parent) {
    ++active_frames;
    if (ancestor->value->kind != value->kind) continue;
    int same = 0;
    JINJA_CMETA_STATUS status = jinja_same_value(&provider->shared.semantics, ancestor->value, value, &same);
    if (status != JINJA_CMETA_OK) return status;
    if (same) {
      const char *marker = value->kind == JINJA_CMETA_VALUE_LIST ? "[...]"
          : value->kind == JINJA_CMETA_VALUE_TUPLE ? "(...)"
          : value->kind == JINJA_CMETA_VALUE_DICT ? "{...}" : "<Namespace {...}>";
      return jinja_repr_write(provider, out_fn, renderer_data, marker, strlen(marker));
    }
  }
  /* Lazy loop length may reenter repr with local depth zero. Bound the actual
   * active path before pushing; a recursion marker above needs no new frame. */
  if (active_frames >= JINJA_CMETA_MAX_BLOCK_DEPTH) return JINJA_CMETA_ERR_CAPACITY;
  const JINJA_CMETA_REPR_FRAME frame = {provider->repr_frame, value};
  provider->repr_frame = &frame;
  JINJA_CMETA_STATUS status = jinja_dump_value_repr_impl(provider, value, depth, out_fn, renderer_data);
  provider->repr_frame = frame.parent;
  return status;
}

static JINJA_CMETA_STATUS jinja_dump_value_repr_impl(JINJA_CMETA_PROVIDER *provider,
                                                const JINJA_CMETA_VALUE *value, size_t depth,
                                                int (*out_fn)(const char *, size_t, void *),
                                                void *renderer_data) {
  JINJA_CMETA_SCALAR scalar;
  JINJA_CMETA_STATUS status;
  enum { JINJA_VALUE_REPR_CAPACITY = 96 };
  char buffer[JINJA_VALUE_REPR_CAPACITY];
  size_t size = 0u;

  if (value->kind == JINJA_CMETA_VALUE_TEMPLATE)
    return jinja_repr_write(provider, out_fn, renderer_data, jinja_template_reference_repr,
        sizeof(jinja_template_reference_repr) - 1u);
  if (value->kind == JINJA_CMETA_VALUE_MODULE) {
    if (value->instance == NULL || value->instance->module_state != JINJA_CMETA_MODULE_READY)
      return JINJA_CMETA_ERR_METADATA;
    static const char prefix[] = "<TemplateModule ";
    status = jinja_repr_write(provider, out_fn, renderer_data, prefix, sizeof(prefix) - 1u);
    if (status == JINJA_CMETA_OK)
      status = jinja_dump_string_repr(provider, value->instance->templ->name, out_fn, renderer_data);
    if (status == JINJA_CMETA_OK)
      status = jinja_repr_write(provider, out_fn, renderer_data, ">", 1u);
    return status;
  }
  if (value->kind == JINJA_CMETA_VALUE_MISSING) {
    static const char text[] = "missing";
    return jinja_repr_write(provider, out_fn, renderer_data, text, sizeof(text) - 1u);
  }
  if (value->kind == JINJA_CMETA_VALUE_LOOP) {
    JINJA_CMETA_VALUE length;
    status = jinja_loop_attribute(provider, value->loop, vstr_from_cstr("length"), &length);
    if (status != JINJA_CMETA_OK) return status;
    int written = snprintf(buffer, sizeof(buffer), "<LoopContext %zu/%lld>",
        value->loop->loop_current->loop_index + 1u, (long long)length.integer);
    if (written < 0 || (size_t)written >= sizeof(buffer)) return JINJA_CMETA_ERR_RENDER;
    return jinja_repr_write(provider, out_fn, renderer_data, buffer, (size_t)written);
  }
  if (value->kind == JINJA_CMETA_VALUE_CALLABLE) {
    if (value->callable.kind == 0) {
      static const char prefix[] = "<function ";
      status = jinja_repr_write(provider, out_fn, renderer_data, prefix, sizeof(prefix) - 1u);
      if (status == JINJA_CMETA_OK)
        status = jinja_repr_write(provider, out_fn, renderer_data,
            value->callable.host->name.data, value->callable.host->name.len);
      if (status == JINJA_CMETA_OK) status = jinja_repr_write(provider, out_fn, renderer_data, ">", 1u);
      return status;
    }
    const char *text;
    switch (value->callable.kind) {
    case JINJA_CMETA_EXPRESSION_MACRO: {
      if (value->callable.closure == NULL || value->callable.closure->instance == NULL ||
          value->callable.closure->function >= value->callable.closure->instance->templ->function_count)
        return JINJA_CMETA_ERR_METADATA;
      const JINJA_CMETA_TEMPLATE *templ = value->callable.closure->instance->templ;
      const JINJA_CMETA_FUNCTION *function = &templ->functions[value->callable.closure->function];
      static const char prefix[] = "<Macro ";
      static const char anonymous[] = "anonymous";
      status = jinja_repr_write(provider, out_fn, renderer_data, prefix, sizeof(prefix) - 1u);
      if (status == JINJA_CMETA_OK) {
        if (function->name_length == 0u)
          status = jinja_repr_write(provider, out_fn, renderer_data, anonymous, sizeof(anonymous) - 1u);
        else
          status = jinja_dump_string_repr(provider,
              vstr_from_buf(templ->program_strings + function->name_offset, function->name_length),
              out_fn, renderer_data);
      }
      if (status == JINJA_CMETA_OK) status = jinja_repr_write(provider, out_fn, renderer_data, ">", 1u);
      return status;
    }
    case JINJA_CMETA_EXPRESSION_RANGE: text = "<class 'range'>"; break;
    case JINJA_CMETA_EXPRESSION_DICT_CALL: text = "<class 'dict'>"; break;
    case JINJA_CMETA_EXPRESSION_NAMESPACE: text = "<class 'jinja2.utils.Namespace'>"; break;
    case JINJA_CMETA_EXPRESSION_CYCLER: text = "<class 'jinja2.utils.Cycler'>"; break;
    case JINJA_CMETA_EXPRESSION_JOINER: text = "<class 'jinja2.utils.Joiner'>"; break;
    /* Bound-method repr embeds a Python object address; no fabricated host identity. */
    default: return JINJA_CMETA_ERR_RENDER;
    }
    return jinja_repr_write(provider, out_fn, renderer_data, text, strlen(text));
  }
  if (value->kind == JINJA_CMETA_VALUE_NAMESPACE) {
    if (value->namespace_dict == NULL) return JINJA_CMETA_ERR_RENDER;
    static const char prefix[] = "<Namespace ";
    status = jinja_repr_write(provider, out_fn, renderer_data, prefix, sizeof(prefix) - 1u);
    if (status == JINJA_CMETA_OK)
      status = jinja_dump_value_repr(provider, value->namespace_dict, depth + 1u, out_fn, renderer_data);
    if (status == JINJA_CMETA_OK) status = jinja_repr_write(provider, out_fn, renderer_data, ">", 1u);
    return status;
  }
  if (value->kind == JINJA_CMETA_VALUE_RANGE) {
    int written;
    if (value->range.step == 1)
      written = snprintf(buffer, sizeof(buffer), "range(%lld, %lld)", (long long)value->range.start,
                         (long long)value->range.stop);
    else
      written =
          snprintf(buffer, sizeof(buffer), "range(%lld, %lld, %lld)", (long long)value->range.start,
                   (long long)value->range.stop, (long long)value->range.step);
    if (written < 0 || (size_t)written >= sizeof(buffer)) return JINJA_CMETA_ERR_RENDER;
    return jinja_repr_write(provider, out_fn, renderer_data, buffer, (size_t)written);
  }
  if (value->kind == JINJA_CMETA_VALUE_DICT) {
    size_t position;
    size_t written = 0u;
    status = jinja_repr_write(provider, out_fn, renderer_data, "{", 1u);
    for (position = 0u; status == JINJA_CMETA_OK && position < value->collection_item_count;
         ++position) {
      JINJA_CMETA_VALUE key;
      JINJA_CMETA_VALUE item;
      JINJA_CMETA_VALUE ignored;
      int first;
      int found = 0;

      status = jinja_dict_entry_is_first(&provider->shared.semantics, value, position, 0u, &first);
      if (status != JINJA_CMETA_OK || !first) continue;
      status = jinja_dict_entry_value(&provider->shared.semantics, value, position, 0u, &key, &ignored);
      if (status == JINJA_CMETA_OK)
        status = jinja_dict_lookup(&provider->shared.semantics, value, &key, 0u, &item, &found);
      if (status == JINJA_CMETA_OK && !found) status = JINJA_CMETA_ERR_RENDER;
      if (status == JINJA_CMETA_OK && written != 0u)
        status = jinja_repr_write(provider, out_fn, renderer_data, ", ", 2u);
      if (status == JINJA_CMETA_OK)
        status = jinja_dump_value_repr(provider, &key, depth + 1u, out_fn, renderer_data);
      if (status == JINJA_CMETA_OK)
        status = jinja_repr_write(provider, out_fn, renderer_data, ": ", 2u);
      if (status == JINJA_CMETA_OK)
        status = jinja_dump_value_repr(provider, &item, depth + 1u, out_fn, renderer_data);
      if (status == JINJA_CMETA_OK) ++written;
    }
    if (status == JINJA_CMETA_OK)
      status = jinja_repr_write(provider, out_fn, renderer_data, "}", 1u);
    return status;
  }
  if (jinja_value_is_collection(value->kind)) {
    const int tuple = value->kind == JINJA_CMETA_VALUE_TUPLE;
    size_t i;
    status = jinja_repr_write(provider, out_fn, renderer_data, tuple ? "(" : "[", 1u);
    for (i = 0u; status == JINJA_CMETA_OK && i < value->collection_item_count; ++i) {
      JINJA_CMETA_VALUE item;
      if (i != 0u) status = jinja_repr_write(provider, out_fn, renderer_data, ", ", 2u);
      if (status == JINJA_CMETA_OK)
        status = jinja_collection_item_value(&provider->shared.semantics, value, i, depth, &item);
      if (status == JINJA_CMETA_OK)
        status = jinja_dump_value_repr(provider, &item, depth + 1u, out_fn, renderer_data);
    }
    if (status == JINJA_CMETA_OK && tuple && value->collection_item_count == 1u)
      status = jinja_repr_write(provider, out_fn, renderer_data, ",", 1u);
    if (status == JINJA_CMETA_OK)
      status = jinja_repr_write(provider, out_fn, renderer_data, tuple ? ")" : "]", 1u);
    return status;
  }
  if (value->kind == JINJA_CMETA_VALUE_UNDEFINED)
    return jinja_repr_write(provider, out_fn, renderer_data, "Undefined", 9u);
  if (value->kind == JINJA_CMETA_VALUE_NONE)
    return jinja_repr_write(provider, out_fn, renderer_data, "None", 4u);

  status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, value, &scalar);
  if (status != JINJA_CMETA_OK) return status;
  switch (scalar.kind) {
  case JINJA_CMETA_SCALAR_BOOL:
    return jinja_repr_write(provider, out_fn, renderer_data, scalar.boolean ? "True" : "False",
                            scalar.boolean ? 4u : 5u);
  case JINJA_CMETA_SCALAR_SINT: {
    int written = snprintf(buffer, sizeof(buffer), "%lld", (long long)scalar.sint);
    if (written < 0 || (size_t)written >= sizeof(buffer)) return JINJA_CMETA_ERR_RENDER;
    size = (size_t)written;
    break;
  }
  case JINJA_CMETA_SCALAR_UINT: {
    int written = snprintf(buffer, sizeof(buffer), "%llu", (unsigned long long)scalar.uint);
    if (written < 0 || (size_t)written >= sizeof(buffer)) return JINJA_CMETA_ERR_RENDER;
    size = (size_t)written;
    break;
  }
  case JINJA_CMETA_SCALAR_FLOAT:
    if (!jinja_float_format(scalar.floating, buffer, sizeof(buffer), &size))
      return JINJA_CMETA_ERR_RENDER;
    break;
  case JINJA_CMETA_SCALAR_STRING: {
    const int markup = jinja_value_is_safe(value);
    if (markup) {
      static const char prefix[] = "Markup(";
      status = jinja_repr_write(provider, out_fn, renderer_data, prefix, sizeof(prefix) - 1u);
    }
    if (status == JINJA_CMETA_OK)
      status = jinja_dump_string_repr(provider, vstr_from_buf((const char *)scalar.data, scalar.size),
                                      out_fn, renderer_data);
    if (status == JINJA_CMETA_OK && markup)
      status = jinja_repr_write(provider, out_fn, renderer_data, ")", 1u);
    return status;
  }
  case JINJA_CMETA_SCALAR_NONE:
    return jinja_repr_write(provider, out_fn, renderer_data, "None", 4u);
  case JINJA_CMETA_SCALAR_UNDEFINED:
    return jinja_repr_write(provider, out_fn, renderer_data, "Undefined", 9u);
  }
  return jinja_repr_write(provider, out_fn, renderer_data, buffer, size);
}

static int jinja_dump(void *opaque_node, int (*out_fn)(const char *, size_t, void *),
                      void *renderer_data, void *provider_data) {
  JINJA_CMETA_NODE *node = (JINJA_CMETA_NODE *)opaque_node;
  JINJA_CMETA_PROVIDER *provider = (JINJA_CMETA_PROVIDER *)provider_data;
  char buffer[64];
  int written = 0;

  if (node == NULL || out_fn == NULL || provider->shared.status != JINJA_CMETA_OK) return -1;
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_CYCLER ||
      node->expression_kind == JINJA_CMETA_EXPRESSION_JOINER) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
    return -1;
  }
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_SELF) {
    return out_fn(jinja_template_reference_repr, sizeof(jinja_template_reference_repr) - 1u, renderer_data);
  }
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_MODULE) {
    if (node->instance == NULL || node->instance->module_state != JINJA_CMETA_MODULE_READY) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
      return -1;
    }
    return out_fn(node->instance->module_body.data, node->instance->module_body.len, renderer_data);
  }
  if (node->is_loop_object || node->is_missing) {
    JINJA_CMETA_VALUE value = jinja_value_from_node(node);
    JINJA_CMETA_STATUS status = jinja_dump_value_repr(provider, &value, 0u, out_fn, renderer_data);
    if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
    return status == JINJA_CMETA_OK ? 0 : -1;
  }
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_NAMESPACE ||
      node->expression_kind == JINJA_CMETA_EXPRESSION_CALL) {
    JINJA_CMETA_VALUE value = jinja_value_from_node(node);
    JINJA_CMETA_STATUS status = jinja_dump_value_repr(provider, &value, 0u, out_fn, renderer_data);
    if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
    return status == JINJA_CMETA_OK ? 0 : -1;
  }
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_ITEMS) {
    /* Object repr policy is tracked by issue #26; never silently emit nothing. */
    jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
    return -1;
  }
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_RANGE) {
    JINJA_CMETA_VALUE value = {.kind = JINJA_CMETA_VALUE_RANGE, .range = node->range};
    JINJA_CMETA_STATUS status = jinja_dump_value_repr(provider, &value, 0u, out_fn, renderer_data);
    if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
    return status == JINJA_CMETA_OK ? 0 : -1;
  }
  if (jinja_expression_is_container(node->expression_kind)) {
    JINJA_CMETA_VALUE value = {
        .identity = node->value_identity,
        .kind = node->expression_kind == JINJA_CMETA_EXPRESSION_LIST    ? JINJA_CMETA_VALUE_LIST
                : node->expression_kind == JINJA_CMETA_EXPRESSION_TUPLE ? JINJA_CMETA_VALUE_TUPLE
                                                                        : JINJA_CMETA_VALUE_DICT,
        .collection_values = node->collection_values,
        .collection_item_count = node->collection_item_count};
    JINJA_CMETA_STATUS status = jinja_dump_value_repr(provider, &value, 0u, out_fn, renderer_data);
    if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
    return status == JINJA_CMETA_OK ? 0 : -1;
  }
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_BOOL && node->desc->kind == CMETA_DATA_BOOL) {
    bool value;
    memcpy(&value, node->object, sizeof(value));
    return out_fn(value ? "True" : "False", value ? 4u : 5u, renderer_data);
  }
  switch (node->desc->kind) {
  case CMETA_DATA_BOOL: {
    bool value;
    memcpy(&value, node->object, sizeof(value));
    return out_fn(value ? "true" : "false", value ? 4u : 5u, renderer_data);
  }
  case CMETA_DATA_SINT: {
    int64_t value;
    JINJA_CMETA_STATUS status = jinja_read_signed(jinja_node_view(node), &value);
    if (status != JINJA_CMETA_OK) {
      jinja_provider_fail(provider, status);
      return -1;
    }
    written = snprintf(buffer, sizeof(buffer), "%lld", (long long)value);
    break;
  }
  case CMETA_DATA_UINT: {
    uint64_t value;
    JINJA_CMETA_STATUS status = jinja_read_unsigned(jinja_node_view(node), &value);
    if (status != JINJA_CMETA_OK) {
      jinja_provider_fail(provider, status);
      return -1;
    }
    written = snprintf(buffer, sizeof(buffer), "%llu", (unsigned long long)value);
    break;
  }
  case CMETA_DATA_FLOAT: {
    double value;
    size_t size;
    JINJA_CMETA_STATUS status = jinja_read_float(jinja_node_view(node), &value);
    if (status != JINJA_CMETA_OK) {
      jinja_provider_fail(provider, status);
      return -1;
    }
    if (!jinja_float_format(value, buffer, sizeof(buffer), &size)) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
      return -1;
    }
    written = (int)size;
    break;
  }
  case CMETA_DATA_STRING:
  case CMETA_DATA_BYTES: {
    const unsigned char *data = NULL;
    size_t size = 0u;
    cmeta_status status =
        cmeta_data_buffer_read(node->desc, node->object, provider->shared.semantics.max_string_bytes, &data, &size);
    if (status != CMETA_OK) {
      jinja_provider_fail(provider, status == CMETA_CAPACITY_EXCEEDED ? JINJA_CMETA_ERR_CAPACITY
                                                                      : JINJA_CMETA_ERR_METADATA);
      return -1;
    }
    if (size == 0u) return 0;
    if (out_fn((const char *)data, size, renderer_data) != 0) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
      return -1;
    }
    return 0;
  }
  case CMETA_DATA_ENUM: {
    const cmeta_data_enum_shape *shape = (const cmeta_data_enum_shape *)node->desc->shape;
    int64_t value;
    const char *text;
    if (cmeta_data_enum_read(node->desc, node->object, &value) != CMETA_OK || shape == NULL ||
        (text = cmeta_enum_to_string(shape->meta, value)) == NULL) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
      return -1;
    }
    return out_fn(text, strlen(text), renderer_data);
  }
  case CMETA_DATA_STRUCT:
  case CMETA_DATA_CUSTOM:
    return 0;
  default:
    jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
    return -1;
  }

  if (written < 0 || (size_t)written >= sizeof(buffer)) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
    return -1;
  }
  if (out_fn(buffer, (size_t)written, renderer_data) != 0) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
    return -1;
  }
  return 0;
}

static int jinja_borrowed_truthy(JINJA_CMETA_PROVIDER *provider, JINJA_CMETA_BORROWED_VIEW node) {
  if (node.object == NULL || !cmeta_data_desc_valid(node.desc)) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
    return 0;
  }
  switch (node.desc->kind) {
  case CMETA_DATA_BOOL: {
    bool value;
    memcpy(&value, node.object, sizeof(value));
    return value != false;
  }
  case CMETA_DATA_SINT: {
    int64_t value;
    JINJA_CMETA_STATUS status = jinja_read_signed(node, &value);
    if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
    return status == JINJA_CMETA_OK && value != 0;
  }
  case CMETA_DATA_UINT: {
    uint64_t value;
    JINJA_CMETA_STATUS status = jinja_read_unsigned(node, &value);
    if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
    return status == JINJA_CMETA_OK && value != 0u;
  }
  case CMETA_DATA_FLOAT: {
    double value;
    JINJA_CMETA_STATUS status = jinja_read_float(node, &value);
    if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
    return status == JINJA_CMETA_OK && value != 0.0;
  }
  case CMETA_DATA_STRING:
  case CMETA_DATA_BYTES: {
    const unsigned char *data = NULL;
    size_t size = 0u;
    cmeta_status status =
        cmeta_data_buffer_read(node.desc, node.object, provider->shared.semantics.max_string_bytes, &data, &size);
    if (status != CMETA_OK)
      jinja_provider_fail(provider, status == CMETA_CAPACITY_EXCEEDED ? JINJA_CMETA_ERR_CAPACITY
                                                                      : JINJA_CMETA_ERR_METADATA);
    return status == CMETA_OK && size != 0u;
  }
  case CMETA_DATA_ENUM: {
    int64_t value;
    cmeta_status status = cmeta_data_enum_read(node.desc, node.object, &value);
    if (status != CMETA_OK) jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
    return status == CMETA_OK && value != 0;
  }
  case CMETA_DATA_STRUCT:
    return 1;
  case CMETA_DATA_SEQUENCE:
  case CMETA_DATA_SET: {
    size_t count = 0u;
    JINJA_CMETA_STATUS status = jinja_collection_length(node, &count);
    if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
    return status == JINJA_CMETA_OK && count != 0u;
  }
  case CMETA_DATA_MAP: {
    size_t count = 0u;
    JINJA_CMETA_STATUS status =
        jinja_map_unique_count(&provider->shared.semantics, node, 0u, &count);
    if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
    return status == JINJA_CMETA_OK && count != 0u;
  }
  case CMETA_DATA_CUSTOM:
    jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
    return 0;
  default:
    jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
    return 0;
  }
}

static JINJA_CMETA_NODE *jinja_iteration_child_at(JINJA_CMETA_NODE *node, unsigned index,
                                                 JINJA_CMETA_PROVIDER *provider) {
  if (node == NULL || provider->shared.status != JINJA_CMETA_OK) return NULL;
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_ITEMS ||
      (node->loop_state != NULL && node->loop_state->source != NULL)) {
    JINJA_CMETA_STATUS status = jinja_iterator_cache_until(provider, node, (size_t)index);
    if (status != JINJA_CMETA_OK) {
      jinja_provider_fail(provider, status);
      return NULL;
    }
    if ((size_t)index >= node->iterator_cached_count) return NULL;
    return jinja_provider_iteration_child(
        jinja_provider_value_node(provider, &node->iterator_cache[index], node->parent),
        (size_t)index, SIZE_MAX, node);
  }
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_RANGE) {
    if (node->range.count > UINT_MAX || node->range.count > provider->shared.semantics.node_capacity) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_CAPACITY);
      return NULL;
    }
    if ((uint64_t)index >= node->range.count) return NULL;
    return jinja_provider_iteration_child(
        jinja_provider_integer_node(provider, jinja_range_item(&node->range, index), node), index,
        (size_t)node->range.count, node);
  }
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_DICT) {
    JINJA_CMETA_VALUE dict = {.kind = JINJA_CMETA_VALUE_DICT,
                              .collection_values = node->collection_values,
                              .collection_item_count = node->collection_item_count};
    JINJA_CMETA_VALUE key;
    JINJA_CMETA_STATUS status;
    if ((size_t)index >= node->owned_sequence.count) return NULL;
    status = jinja_dict_key_by_unique_index(&provider->shared.semantics, &dict, (size_t)index, 0u, &key);
    if (status != JINJA_CMETA_OK) {
      jinja_provider_fail(provider, status);
      return NULL;
    }
    return jinja_provider_iteration_child(
        jinja_provider_value_node(provider, &key, node->parent), (size_t)index,
        node->owned_sequence.count, node);
  }
  if (jinja_expression_is_collection(node->expression_kind)) {
    if ((size_t)index >= node->collection_item_count) return NULL;
    if (node->collection_values == NULL) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
      return NULL;
    }
    return jinja_provider_iteration_child(jinja_provider_value_node(provider,
                                                                    &node->collection_values[index],
                                                                    node->parent),
                                          (size_t)index, node->collection_item_count, node);
  }
  if (jinja_is_collection_desc(node->desc)) {
    JINJA_CMETA_COLLECTION_CURSOR *cursor = node->collection_cursor;
    const void *element = NULL;
    if (cursor == NULL) {
      cursor = (JINJA_CMETA_COLLECTION_CURSOR *)jinja_provider_zero(provider, 1u, sizeof(*cursor));
      if (cursor == NULL) return NULL;
      stl_status stored = STL_OK;
      if (provider->shared.collection_cursors == NULL) {
        const stl_allocator allocator = jinja_cmeta_memory_allocator(provider->shared.memory);
        stored = vec_alloc_new_bytes(sizeof(cursor), _Alignof(JINJA_CMETA_COLLECTION_CURSOR *),
            provider->shared.semantics.node_capacity, &allocator, &provider->shared.collection_cursors);
      }
      if (stored == STL_OK) stored = vec_alloc_push(provider->shared.collection_cursors, &cursor);
      if (stored != STL_OK) {
        jinja_cmeta_memory_drop(cursor);
        jinja_provider_fail(provider, jinja_cmeta_values_status(stored));
        return NULL;
      }
      node->collection_cursor = cursor;
      JINJA_CMETA_STATUS status = jinja_collection_borrow_begin(jinja_node_view(node), &cursor->borrow);
      if (status == JINJA_CMETA_OK)
        status = jinja_borrow_status(cmeta_data_collection_borrow_size(&cursor->borrow, &cursor->count));
      if (status != JINJA_CMETA_OK) {
        jinja_provider_fail(provider, status);
        return NULL;
      }
      if (cursor->count > (size_t)UINT_MAX || cursor->count > provider->shared.semantics.node_capacity) {
        jinja_provider_fail(provider, JINJA_CMETA_ERR_CAPACITY);
        return NULL;
      }
    }
    if ((size_t)index != cursor->index) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
      return NULL;
    }
    if (cursor->index == cursor->count) {
      size_t count;
      JINJA_CMETA_STATUS status = jinja_borrow_status(
          cmeta_data_collection_borrow_size(&cursor->borrow, &count));
      if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
      return NULL;
    }
    cmeta_gen_status generated = cmeta_data_collection_borrow_next(&cursor->borrow, &element);
    if ((generated != CMETA_GEN_VALUE && generated != CMETA_GEN_VALUE_AND_DONE) ||
        element == NULL || cursor->index >= cursor->count) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
      return NULL;
    }
    ++cursor->index;
    return jinja_provider_iteration_child(
        jinja_provider_node(provider, element, cursor->borrow.element, node),
        (size_t)index, cursor->count, node);
  }
  if (jinja_is_map_desc(node->desc)) {
    JINJA_CMETA_VALUE key;
    size_t count = 0u;
    JINJA_CMETA_STATUS status =
        jinja_map_unique_count(&provider->shared.semantics, jinja_node_view(node), 0u, &count);
    if (status != JINJA_CMETA_OK || count > (size_t)UINT_MAX ||
        count > provider->shared.semantics.node_capacity) {
      jinja_provider_fail(
          provider, status != JINJA_CMETA_OK ? status : JINJA_CMETA_ERR_CAPACITY);
      return NULL;
    }
    if ((size_t)index >= count) return NULL;
    status = jinja_map_key_by_unique_index(&provider->shared.semantics, jinja_node_view(node), (size_t)index, 0u, &key);
    if (status != JINJA_CMETA_OK) {
      jinja_provider_fail(provider, status);
      return NULL;
    }
    return jinja_provider_iteration_child(
        jinja_provider_value_node(provider, &key, node),
        (size_t)index, count, node);
  }
  jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
  return NULL;
}


static int jinja_output_verbatim(const char *text, size_t size, void *opaque) {
  JINJA_CMETA_PROVIDER *provider = (JINJA_CMETA_PROVIDER *)opaque;
  if (jinja_output_suppressed(provider)) return 0;
  if (provider->shared.status != JINJA_CMETA_OK) return -1;
  if (provider->capture_depth != 0u) {
    size_t slot = provider->capture_stack[provider->capture_depth - 1u];
    JINJA_CMETA_STATUS append_status;
    if (provider->shared.capture_bytes > provider->shared.semantics.max_string_bytes ||
        size > provider->shared.semantics.max_string_bytes - provider->shared.capture_bytes ||
        !jinja_cmeta_string_append_fits(jinja_cmeta_text_length(&provider->shared.capture_buffers[slot]), size, SIZE_MAX)) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_CAPACITY);
      return -1;
    }
    append_status = jinja_cmeta_text_append(&provider->shared.capture_buffers[slot], text, size);
    if (append_status != JINJA_CMETA_OK) {
      jinja_provider_fail(provider, append_status);
      return -1;
    }
    provider->shared.capture_bytes += size;
    return 0;
  }
  return provider->shared.renderer->write(text, size, provider->shared.renderer_data);
}

static int jinja_output_escaped(const char *text, size_t size, void *opaque) {
  return jinja_html_write(text, size, jinja_output_verbatim, opaque);
}

typedef struct JINJA_LOOP_FRAME {
  JINJA_CMETA_ACTIVATION *activation;
  size_t lexical_scope;
  JINJA_CMETA_NODE *sequence;
  JINJA_CMETA_NODE *parent;
  size_t opener;
  uint8_t scope_depth;
  uint8_t capture_depth;
  uint8_t escaping_depth;
  uint8_t autoescape;
  uint8_t completed_body;
  uint8_t continuing;
} JINJA_LOOP_FRAME;

static JINJA_CMETA_STATUS jinja_program_value(JINJA_CMETA_PROVIDER *provider,
                                               JINJA_CMETA_NODE *context,
                                               const JINJA_CMETA_INSTRUCTION *instruction,
                                               JINJA_CMETA_VALUE *value) {
  JINJA_CMETA_STATUS status;
  if (instruction->expression != SIZE_MAX) {
    status = jinja_expression_value(provider, context, instruction->expression, 0u, value);
    return status;
  }
  {
    JINJA_CMETA_OPERAND path = {
        .kind = JINJA_CMETA_OPERAND_PATH,
        .text = vstr_from_buf(provider->instance->templ->program_strings + instruction->offset,
                              instruction->length)};
    return jinja_value_from_operand(provider, context, &path, value);
  }
}

static JINJA_CMETA_STATUS jinja_unpack_values(JINJA_CMETA_PROVIDER *provider,
                                               JINJA_CMETA_VALUE *value, size_t count,
                                               JINJA_CMETA_VALUE *items) {
  JINJA_CMETA_STATUS status;
  JINJA_CMETA_VALUE length;
  if (value->kind != JINJA_CMETA_VALUE_ITERATOR && value->kind != JINJA_CMETA_VALUE_LOOP) {
    status = jinja_value_length(provider, value, &length);
    if (status != JINJA_CMETA_OK) return status;
    if ((uint64_t)length.integer != count) return JINJA_CMETA_ERR_RENDER;
    return jinja_materialize_list(provider, value, items);
  }
  /* Consume exactly the requested items and one exhaustion probe. Do not drain
   * the entire iterator on an arity error or give aliases a second cursor. */
  size_t offset = provider->shared.collection_value_count;
  if (count > provider->shared.semantics.node_capacity || offset > jinja_value_slot_limit(provider) ||
      count > jinja_value_slot_limit(provider) - offset)
    return JINJA_CMETA_ERR_CAPACITY;
  status = jinja_ensure_collection_storage(provider, count);
  if (status != JINJA_CMETA_OK) return status;
  provider->shared.collection_value_count += count;
  for (size_t i = 0u; i <= count; ++i) {
    JINJA_CMETA_VALUE item;
    int found;
    status = jinja_iterator_next(provider,
        jinja_iterator_for_value(value, &(JINJA_CMETA_ITERATOR_STATE){0}), &item, &found);
    if (status != JINJA_CMETA_OK) return status;
    if (found != (i < count)) return JINJA_CMETA_ERR_RENDER;
    if (i < count) {
      (*jinja_cmeta_values_at(&provider->shared.values, offset + i)) = item;
    }
  }
  *items = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_LIST,
                               .collection_item_count = count,
                               .collection_values = count ? jinja_cmeta_values_at(&provider->shared.values, offset) : NULL};
  return JINJA_CMETA_OK;
}

/* Preorder target instructions are bounded by the parser's node limit. All
 * shapes are checked before publishing any name, so RHS aliases see old values. */
static JINJA_CMETA_STATUS jinja_namespace_target(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_INSTRUCTION *target, JINJA_CMETA_VALUE **dict, vstr *attribute) {
  if (target->target == 0u || target->attribute_offset <= target->target ||
      target->attribute_offset >= target->length) return JINJA_CMETA_ERR_RENDER;
  vstr name = vstr_from_buf(provider->instance->templ->program_strings + target->offset, target->target);
  const JINJA_CMETA_VALUE *owner = jinja_binding_find(provider, name);
  if (provider->shared.status != JINJA_CMETA_OK) return provider->shared.status;
  if (owner == NULL || owner->kind != JINJA_CMETA_VALUE_NAMESPACE || owner->namespace_dict == NULL)
    return JINJA_CMETA_ERR_RENDER;
  *dict = owner->namespace_dict;
  *attribute = vstr_from_buf(provider->instance->templ->program_strings + target->offset + target->attribute_offset,
                            target->length - target->attribute_offset);
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_namespace_guard(JINJA_CMETA_PROVIDER *provider, size_t pc) {
  size_t end = provider->instance->templ->instructions[pc].end;
  if (end > provider->instance->templ->instruction_count || end <= pc) return JINJA_CMETA_ERR_RENDER;
  for (; pc < end; ++pc) {
    const JINJA_CMETA_INSTRUCTION *target = &provider->instance->templ->instructions[pc];
    if (target->opcode == JINJA_CMETA_OP_ASSIGN_ATTRIBUTE) {
      JINJA_CMETA_VALUE *dict;
      vstr attribute;
      JINJA_CMETA_STATUS status = jinja_namespace_target(provider, target, &dict, &attribute);
      if (status != JINJA_CMETA_OK) return status;
    }
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_assignment_write(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_BINDING *pending) {
  if (pending->attribute == NULL) return jinja_binding_write(provider, pending->name, &pending->value);
  JINJA_CMETA_VALUE *dict;
  vstr attribute;
  JINJA_CMETA_STATUS status = jinja_namespace_target(provider, pending->attribute, &dict, &attribute);
  if (status != JINJA_CMETA_OK) return status;
  JINJA_CMETA_VALUE key = {.kind = JINJA_CMETA_VALUE_STRING, .string = attribute};
  return jinja_dict_snapshot_write(provider, dict, &key, &pending->value);
}

static JINJA_CMETA_STATUS jinja_collect_assignment(JINJA_CMETA_PROVIDER *provider,
                                                  JINJA_CMETA_NODE *context, size_t *pc,
                                                  JINJA_CMETA_VALUE *value,
                                                  JINJA_CMETA_BINDING *pending, size_t *count,
                                                  size_t depth) {
  const JINJA_CMETA_TEMPLATE *templ = provider->instance->templ;
  if (*pc >= templ->instruction_count) return JINJA_CMETA_ERR_RENDER;
  if (depth >= JINJA_CMETA_MAX_COMPILED_EXPRESSIONS) return JINJA_CMETA_ERR_CAPACITY;
  const JINJA_CMETA_INSTRUCTION *target = &templ->instructions[(*pc)++];
  if (target->opcode == JINJA_CMETA_OP_ASSIGN || target->opcode == JINJA_CMETA_OP_ASSIGN_ATTRIBUTE) {
    if (*count == JINJA_CMETA_MAX_COMPILED_EXPRESSIONS) return JINJA_CMETA_ERR_CAPACITY;
    pending[(*count)++] = (JINJA_CMETA_BINDING){
        vstr_from_buf(templ->program_strings + target->offset, target->length), *value,
        target->opcode == JINJA_CMETA_OP_ASSIGN_ATTRIBUTE ? target : NULL};
    return JINJA_CMETA_OK;
  }
  if (target->opcode != JINJA_CMETA_OP_UNPACK ||
      target->target > JINJA_CMETA_MAX_COMPILED_EXPRESSIONS)
    return JINJA_CMETA_ERR_RENDER;
  JINJA_CMETA_VALUE items;
  JINJA_CMETA_STATUS status = jinja_unpack_values(provider, value, target->target, &items);
  if (status != JINJA_CMETA_OK) return status;
  for (size_t i = 0u; i < target->target; ++i) {
    JINJA_CMETA_VALUE item = items.collection_values[i];
    status = jinja_collect_assignment(provider, context, pc, &item,
                                       pending, count, depth + 1u);
    if (status != JINJA_CMETA_OK) return status;
  }
  return *pc == target->end ? JINJA_CMETA_OK : JINJA_CMETA_ERR_RENDER;
}

static JINJA_CMETA_STATUS jinja_publish_assignments(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_BINDING *pending, size_t count) {
  size_t needed = 0u;
  size_t first = provider->scope_depth == 0u ? 0u : provider->scopes[provider->scope_depth - 1u].first_binding;
  JINJA_CMETA_STATUS status;
  /* Preflight distinct new slots before overwriting an existing binding. */
  for (size_t i = 0u; i < count; ++i) {
    if (provider->activation != NULL) {
      if (pending[i].attribute == NULL && jinja_lexical_binding(provider, pending[i].name, 1) == NULL)
        return JINJA_CMETA_ERR_METADATA;
    }
    int found = 0;
    if (pending[i].attribute != NULL) continue;
    for (size_t j = first; j < provider->binding_count && !found; ++j)
      found = pending[i].name.len == provider->shared.bindings[j].len &&
              memcmp(pending[i].name.data, provider->shared.bindings[j].data, pending[i].name.len) == 0;
    for (size_t j = 0u; j < i && !found; ++j)
      found = pending[i].name.len == pending[j].name.len &&
              memcmp(pending[i].name.data, pending[j].name.data, pending[i].name.len) == 0;
    if (!found) ++needed;
  }
  if (needed > provider->shared.semantics.node_capacity - provider->binding_count) return JINJA_CMETA_ERR_CAPACITY;
  for (size_t i = 0u; i < count; ++i) {
    status = jinja_assignment_write(provider, &pending[i]);
    if (status != JINJA_CMETA_OK) return status;
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_unpack_assignment(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, size_t *pc, JINJA_CMETA_VALUE *value) {
  JINJA_CMETA_BINDING pending[JINJA_CMETA_MAX_COMPILED_EXPRESSIONS];
  size_t count = 0u;
  JINJA_CMETA_STATUS status = jinja_collect_assignment(provider, context, pc, value, pending, &count, 0u);
  return status == JINJA_CMETA_OK ? jinja_publish_assignments(provider, pending, count) : status;
}

/* Rebuild the yielded target shape from its final bindings. This preserves
 * repeated names and avoids consuming an unpacked iterator again in the body.
 * O(target nodes * active bindings), bounded by the compiled target tree. */
static JINJA_CMETA_STATUS jinja_assignment_result(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, size_t *pc, size_t depth, JINJA_CMETA_VALUE *value) {
  if (*pc >= provider->instance->templ->instruction_count) return JINJA_CMETA_ERR_RENDER;
  if (depth >= JINJA_CMETA_MAX_COMPILED_EXPRESSIONS) return JINJA_CMETA_ERR_CAPACITY;
  const JINJA_CMETA_INSTRUCTION *target = &provider->instance->templ->instructions[(*pc)++];
  if (target->opcode == JINJA_CMETA_OP_ASSIGN) {
    const JINJA_CMETA_VALUE *binding = jinja_binding_find(provider,
        vstr_from_buf(provider->instance->templ->program_strings + target->offset, target->length));
    if (provider->shared.status != JINJA_CMETA_OK) return provider->shared.status;
    if (binding == NULL) return JINJA_CMETA_ERR_RENDER;
    *value = *binding;
    return JINJA_CMETA_OK;
  }
  if (target->opcode != JINJA_CMETA_OP_UNPACK) return JINJA_CMETA_ERR_RENDER;
  size_t offset = provider->shared.collection_value_count;
  size_t count = target->target;
  if (offset > jinja_value_slot_limit(provider) ||
      count > jinja_value_slot_limit(provider) - offset) return JINJA_CMETA_ERR_CAPACITY;
  JINJA_CMETA_STATUS status = jinja_ensure_collection_storage(provider, count);
  if (status != JINJA_CMETA_OK) return status;
  provider->shared.collection_value_count += count;
  for (size_t i = 0u; i < count; ++i) {
    status = jinja_assignment_result(provider, context, pc, depth + 1u,
        jinja_cmeta_values_at(&provider->shared.values, offset + i));
    if (status != JINJA_CMETA_OK) return status;
  }
  *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_TUPLE,
      .collection_item_count = count,
      .collection_values = count ? jinja_cmeta_values_at(&provider->shared.values, offset) : NULL};
  return *pc == target->end ? JINJA_CMETA_OK : JINJA_CMETA_ERR_RENDER;
}

/* The source cursor is authoritative. Cache only admitted values; length drains
 * on demand, while index/neighbor requests stop at the required admitted item.
 * Both rejected scans and retained values remain bounded by render budgets. */
JINJA_CMETA_STATUS jinja_filtered_cache_until(JINJA_CMETA_PROVIDER *provider,
                                                    JINJA_CMETA_NODE *node, size_t index) {
  JINJA_CMETA_STATUS status;
  if (!node->iterator_initialized) {
    JINJA_CMETA_NODE *source = node->loop_state->source;
    size_t count;
    if (source->expression_kind == JINJA_CMETA_EXPRESSION_ITEMS) {
      status = jinja_iterator_remaining_bound(provider, source->iterator, &count);
      if (status != JINJA_CMETA_OK) return status;
    } else if (source->expression_kind == JINJA_CMETA_EXPRESSION_RANGE) {
      if (source->range.count > provider->shared.semantics.node_capacity) return JINJA_CMETA_ERR_CAPACITY;
      count = (size_t)source->range.count;
    } else if (jinja_expression_is_collection(source->expression_kind)) {
      count = source->collection_item_count;
    } else if (source->expression_kind == JINJA_CMETA_EXPRESSION_DICT) {
      count = source->owned_sequence.count;
    } else {
      if (source->object == NULL) return JINJA_CMETA_ERR_RENDER;
      if (jinja_is_collection_desc(source->desc))
        status = jinja_collection_length(jinja_node_view(source), &count);
      else if (jinja_is_map_desc(source->desc))
        status = jinja_map_unique_count(&provider->shared.semantics, jinja_node_view(source), 0u, &count);
      else
        return JINJA_CMETA_ERR_RENDER;
      if (status != JINJA_CMETA_OK) return status;
    }
    if (count > provider->shared.semantics.node_capacity) count = provider->shared.semantics.node_capacity;
    size_t offset = provider->shared.collection_value_count;
    if (offset > jinja_value_slot_limit(provider) ||
        count > jinja_value_slot_limit(provider) - offset) return JINJA_CMETA_ERR_CAPACITY;
    status = jinja_ensure_collection_storage(provider, count);
    if (status != JINJA_CMETA_OK) return status;
    node->iterator_cache = count ? jinja_cmeta_values_at(&provider->shared.values, offset) : NULL;
    node->iterator_cache_capacity = count;
    provider->shared.collection_value_count += count;
    node->iterator_initialized = 1;
  }
  while (!node->iterator_done && node->iterator_cached_count <= index) {
    if (node->loop_state->cursor > UINT_MAX) return JINJA_CMETA_ERR_CAPACITY;
    JINJA_CMETA_NODE *child = jinja_iteration_child_at(node->loop_state->source,
        (unsigned)node->loop_state->cursor, provider);
    if (provider->shared.status != JINJA_CMETA_OK) return provider->shared.status;
    if (child == NULL) {
      node->iterator_done = 1;
      break;
    }
    ++node->loop_state->cursor;
    JINJA_CMETA_VALUE item = jinja_value_from_node(child);
    JINJA_CMETA_VALUE test;
    int truth = 0;
    size_t target = node->loop_state->opener + 1u;
    status = jinja_scope_enter(provider);
    if (status != JINJA_CMETA_OK) return status;
    /* Lookahead can run inside the body: the predicate sees its lexical parent,
     * not body-local assignments. New target slots never overwrite live slots. */
    provider->instance = node->loop_state->instance;
    provider->context = node->loop_state->template_context;
    status = jinja_scope_at(provider, node->loop_state->opener,
        JINJA_CMETA_SCOPE_TEST, node->loop_state->activation);
    if (status != JINJA_CMETA_OK) {
      JINJA_CMETA_STATUS leave_status = jinja_scope_leave(provider);
      if (leave_status != JINJA_CMETA_OK) return leave_status;
      return status;
    }
    int body_autoescape = provider->autoescape;
    provider->autoescape = node->loop_state->autoescape;
    status = jinja_unpack_assignment(provider, node->parent, &target, &item);
    if (status == JINJA_CMETA_OK)
      status = jinja_expression_value(provider, node->parent,
          provider->instance->templ->instructions[node->loop_state->opener].filter_expression, 0u, &test);
    if (status == JINJA_CMETA_OK) status = jinja_value_truthy(provider, &test, &truth);
    if (status == JINJA_CMETA_OK && truth) {
      target = node->loop_state->opener + 1u;
      status = jinja_assignment_result(provider, node->parent, &target, 0u, &item);
    }
    provider->autoescape = body_autoescape;
    JINJA_CMETA_STATUS leave_status = jinja_scope_leave(provider);
    if (status != JINJA_CMETA_OK) return status;
    if (leave_status != JINJA_CMETA_OK) return leave_status;
    if (truth) {
      if (node->iterator_cached_count == node->iterator_cache_capacity) return JINJA_CMETA_ERR_CAPACITY;
      node->iterator_cache[node->iterator_cached_count++] = item;
    }
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_with_begin(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, size_t *pc) {
  JINJA_CMETA_BINDING pending[JINJA_CMETA_MAX_COMPILED_EXPRESSIONS];
  size_t count = 0u, next = *pc + 1u;
  size_t end = provider->instance->templ->instructions[*pc].end;
  JINJA_CMETA_STATUS status;
  if (end < next || end > provider->instance->templ->instruction_count) return JINJA_CMETA_ERR_RENDER;
  /* Every initializer sees the enclosing scope; unpack errors still precede
   * later initializer evaluation, as in Jinja's ordered assignment sequence. */
  while (next < end) {
    JINJA_CMETA_VALUE value;
    status = jinja_program_value(provider, context, &provider->instance->templ->instructions[next], &value);
    if (status == JINJA_CMETA_OK)
      status = jinja_collect_assignment(provider, context, &next, &value, pending, &count, 0u);
    if (status != JINJA_CMETA_OK) return status;
  }
  if (next != end) return JINJA_CMETA_ERR_RENDER;
  status = jinja_scope_enter(provider);
  if (status == JINJA_CMETA_OK) status = jinja_scope_at(provider, *pc, JINJA_CMETA_SCOPE_BODY, NULL);
  if (status == JINJA_CMETA_OK) status = jinja_publish_assignments(provider, pending, count);
  if (status == JINJA_CMETA_OK) *pc = end;
  return status;
}

static JINJA_CMETA_STATUS jinja_capture_begin(JINJA_CMETA_PROVIDER *provider) {
  JINJA_CMETA_STATUS status;
  JINJA_CMETA_TEXT bytes = {0};
  if (provider->shared.capture_count == provider->shared.semantics.node_capacity ||
      provider->capture_depth == JINJA_CMETA_MAX_BLOCK_DEPTH) return JINJA_CMETA_ERR_CAPACITY;
  status = jinja_scope_enter(provider);
  if (status != JINJA_CMETA_OK) return status;
  if (provider->shared.capture_buffers == NULL) {
    provider->shared.capture_buffers = (JINJA_CMETA_TEXT *)jinja_provider_zero(provider, provider->shared.semantics.node_capacity, sizeof(*provider->shared.capture_buffers));
    if (provider->shared.capture_buffers == NULL) return provider->shared.status;
  }
  status = jinja_cmeta_text_init(&bytes, provider->shared.memory);
  if (status != JINJA_CMETA_OK) return status;
  provider->shared.capture_buffers[provider->shared.capture_count] = bytes;
  provider->capture_stack[provider->capture_depth++] = provider->shared.capture_count++;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_capture_evaluate(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, const JINJA_CMETA_INSTRUCTION *header, JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_STATUS status;
  if (provider->capture_depth == 0u) return JINJA_CMETA_ERR_RENDER;
  JINJA_CMETA_TEXT bytes = provider->shared.capture_buffers[provider->capture_stack[provider->capture_depth - 1u]];
  /* The buffer is now sealed. Filters run before leaving this local scope,
   * while the resulting immutable view survives until render cleanup. */
  provider->capture_value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
      .string = vstr_from_buf(jinja_cmeta_text_data(&bytes), jinja_cmeta_text_length(&bytes)), .string_safe = provider->autoescape};
  provider->capture_value_active = 1;
  status = jinja_program_value(provider, context, header, result);
  provider->capture_value_active = 0;
  return status;
}

static JINJA_CMETA_STATUS jinja_capture_end(JINJA_CMETA_PROVIDER *provider,
                                            JINJA_CMETA_NODE *context, size_t opener) {
  const JINJA_CMETA_INSTRUCTION *header;
  JINJA_CMETA_VALUE result;
  JINJA_CMETA_STATUS status;
  size_t target = opener + 1u;
  if (opener >= provider->instance->templ->instruction_count) return JINJA_CMETA_ERR_RENDER;
  header = &provider->instance->templ->instructions[opener];
  if (header->opcode != JINJA_CMETA_OP_CAPTURE_BEGIN) return JINJA_CMETA_ERR_RENDER;
  status = jinja_capture_evaluate(provider, context, header, &result);
  if (status != JINJA_CMETA_OK) return status;
  if (provider->autoescape) {
    JINJA_CMETA_VALUE safe;
    status = jinja_safety_value(provider, &result, JINJA_CMETA_EXPRESSION_SAFE, &safe);
    if (status != JINJA_CMETA_OK) return status;
    result = safe;
  }
  --provider->capture_depth;
  status = jinja_scope_leave(provider);
  if (status == JINJA_CMETA_OK) status = jinja_unpack_assignment(provider, context, &target, &result);
  if (status != JINJA_CMETA_OK) return status;
  return target == header->end ? JINJA_CMETA_OK : JINJA_CMETA_ERR_RENDER;
}

static JINJA_CMETA_STATUS jinja_filter_end(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, size_t opener) {
  JINJA_CMETA_VALUE result;
  JINJA_CMETA_NODE *node;
  JINJA_CMETA_STATUS status;
  if (opener >= provider->instance->templ->instruction_count ||
      provider->instance->templ->instructions[opener].opcode != JINJA_CMETA_OP_FILTER_BEGIN)
    return JINJA_CMETA_ERR_RENDER;
  status = jinja_capture_evaluate(provider, context, &provider->instance->templ->instructions[opener], &result);
  if (status != JINJA_CMETA_OK) return status;
  if (!jinja_value_is_string(&result)) return JINJA_CMETA_ERR_RENDER;
  --provider->capture_depth;
  status = jinja_scope_leave(provider);
  if (status != JINJA_CMETA_OK) return status;
  node = jinja_provider_value_node(provider, &result, context);
  if (node == NULL) return provider->shared.status;
  /* FilterBlock writes the returned string directly, unlike interpolation. */
  if (jinja_dump(node, jinja_output_verbatim, provider, provider) != 0)
    return provider->shared.status == JINJA_CMETA_OK ? JINJA_CMETA_ERR_RENDER : provider->shared.status;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_function_value(JINJA_CMETA_PROVIDER *provider,
    size_t function, JINJA_CMETA_VALUE *value) {
  if (function >= provider->instance->templ->function_count || provider->activation == NULL)
    return JINJA_CMETA_ERR_METADATA;
  if (provider->shared.closure_count == provider->shared.semantics.node_capacity) return JINJA_CMETA_ERR_CAPACITY;
  JINJA_CMETA_CLOSURE *closure = (JINJA_CMETA_CLOSURE *)jinja_provider_allocate(provider, 1u, sizeof(*closure));
  if (closure == NULL) return provider->shared.status;
  *closure = (JINJA_CMETA_CLOSURE){.next = provider->shared.closures, .activation = provider->activation,
      .instance = provider->instance, .context = provider->context, .function = function, .autoescape = provider->autoescape};
  provider->shared.closures = closure;
  ++provider->shared.closure_count;
  *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_CALLABLE,
      .callable = {.kind = provider->instance->templ->functions[function].is_block
          ? JINJA_CMETA_EXPRESSION_BLOCK : JINJA_CMETA_EXPRESSION_MACRO, .closure = closure}};
  return JINJA_CMETA_OK;
}

/* Block identity is (defining instance, function), never a bare function index.
 * Linear lookup is bounded by the render's loaded-template/function quotas. */
static JINJA_CMETA_STATUS jinja_block_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_TEMPLATE_INSTANCE *start, vstr name,
    JINJA_CMETA_CONTEXT *context, JINJA_CMETA_VALUE *value) {
  *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
  for (JINJA_CMETA_TEMPLATE_INSTANCE *instance = start; instance != NULL; instance = instance->parent) {
    const JINJA_CMETA_TEMPLATE *templ = instance->templ;
    for (size_t i = 0u; i < templ->function_count; ++i) {
      const JINJA_CMETA_FUNCTION *function = &templ->functions[i];
      if (!function->is_block || function->name_length != name.len ||
          memcmp(templ->program_strings + function->name_offset, name.data, name.len) != 0) continue;
      JINJA_CMETA_TEMPLATE_INSTANCE *saved_instance = provider->instance;
      JINJA_CMETA_ACTIVATION *saved_activation = provider->activation;
      provider->instance = instance;
      provider->activation = instance->root_activation;
      JINJA_CMETA_STATUS status = jinja_function_value(provider, i, value);
      provider->instance = saved_instance;
      provider->activation = saved_activation;
      if (status == JINJA_CMETA_OK) {
        value->callable.closure->activation = NULL;
        value->callable.closure->context = context;
      }
      return status;
    }
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_super_value(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_CLOSURE *block, JINJA_CMETA_VALUE *value) {
  *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
  if (block == NULL) return JINJA_CMETA_OK;
  if (block->instance == NULL || block->function >= block->instance->templ->function_count)
    return JINJA_CMETA_ERR_METADATA;
  const JINJA_CMETA_TEMPLATE *templ = block->instance->templ;
  const JINJA_CMETA_FUNCTION *function = &templ->functions[block->function];
  return jinja_block_value(provider, block->instance->parent,
      vstr_from_buf(templ->program_strings + function->name_offset, function->name_length),
      block->context, value);
}

/* Export provenance lives in the root cells. Resolved inputs and imported
 * aliases are not exports; later ordinary assignments can export that name. */
static JINJA_CMETA_STATUS jinja_module_export(JINJA_CMETA_TEMPLATE_INSTANCE *instance,
    vstr name, JINJA_CMETA_VALUE *value) {
  *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
  if (name.len == 0u || name.data[0] == '_') return JINJA_CMETA_OK;
  for (; instance != NULL; instance = instance->parent) {
    if (instance->root_activation == NULL) return JINJA_CMETA_ERR_METADATA;
    const JINJA_CMETA_TEMPLATE *templ = instance->templ;
    const JINJA_CMETA_LEXICAL_SCOPE *root = &templ->lexical_scopes[0];
    for (size_t i = 0u; i < root->binding_count; ++i) {
      const size_t index = templ->cell_bindings[root->first_binding + i].cell;
      if (!vstr_eq(templ->cells[index].name, name)) continue;
      JINJA_CMETA_CELL_VALUE *cell;
      JINJA_CMETA_STATUS status = jinja_cmeta_activation_cell(instance->root_activation, index, &cell);
      if (status != JINJA_CMETA_OK) return status;
      if (cell->bound && cell->assigned)
        *value = cell->exported ? cell->value :
            (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
      break;
    }
  }
  return JINJA_CMETA_OK;
}
/* First visible binding wins. No payload or name storage is duplicated. */
static JINJA_CMETA_STATUS jinja_context_append(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_CONTEXT *context, vstr name, const JINJA_CMETA_VALUE *value) {
  if (value->kind == JINJA_CMETA_VALUE_MISSING) return JINJA_CMETA_OK;
  for (size_t i = 0u; i < context->count; ++i)
    if (vstr_eq(context->entries[i * 2u].string, name)) return JINJA_CMETA_OK;
  const size_t offset = provider->shared.collection_value_count;
  if (context->count == provider->shared.semantics.node_capacity ||
      jinja_value_slot_limit(provider) - offset < 2u) return JINJA_CMETA_ERR_CAPACITY;
  JINJA_CMETA_STATUS status = jinja_cmeta_values_prepare_context(&provider->shared.values, offset,
      context->count * JINJA_CMETA_VALUE_PAIR_WIDTH);
  if (status != JINJA_CMETA_OK) return status;
  context->entries = jinja_cmeta_values_at(&provider->shared.values,
      offset - context->count * JINJA_CMETA_VALUE_PAIR_WIDTH);
  (*jinja_cmeta_values_at(&provider->shared.values, offset)) = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING, .string = name};
  (*jinja_cmeta_values_at(&provider->shared.values, offset + 1u)) = *value;
  provider->shared.collection_value_count += 2u;
  ++context->count;
  return JINJA_CMETA_OK;
}

/* Snapshot visible locals plus the current template context. O(N²) bounded
 * name comparisons, O(N) VALUE slots; snapshots outlive escaped self/closures. */
static JINJA_CMETA_STATUS jinja_context_derive(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_CONTEXT **result) {
  if (provider->shared.context_count == provider->shared.semantics.node_capacity) return JINJA_CMETA_ERR_CAPACITY;
  JINJA_CMETA_CONTEXT *context = (JINJA_CMETA_CONTEXT *)jinja_provider_zero(provider, 1u, sizeof(*context));
  if (context == NULL) return provider->shared.status;
  context->next = provider->shared.contexts;
  provider->shared.contexts = context;
  ++provider->shared.context_count;
  size_t scope = provider->lexical_scope;
  JINJA_CMETA_ACTIVATION *activation = provider->activation;
  for (;;) {
    const JINJA_CMETA_LEXICAL_SCOPE *frame = &provider->instance->templ->lexical_scopes[scope];
    for (size_t i = 0u; i < frame->binding_count; ++i) {
      size_t index = provider->instance->templ->cell_bindings[frame->first_binding + i].cell;
      JINJA_CMETA_CELL_VALUE *cell;
      JINJA_CMETA_STATUS status = jinja_cmeta_activation_cell(activation, index, &cell);
      if (status != JINJA_CMETA_OK) return status;
      if (cell->bound) status = jinja_context_append(provider, context,
          provider->instance->templ->cells[index].name, &cell->value);
      if (status != JINJA_CMETA_OK) return status;
    }
    if (frame->parent != SIZE_MAX) scope = frame->parent;
    else break;
  }
  JINJA_CMETA_TEMPLATE_INSTANCE *owner = provider->context->owner;
  if (owner != NULL && owner->root_activation != NULL) {
    const JINJA_CMETA_LEXICAL_SCOPE *root = &owner->templ->lexical_scopes[0];
    for (size_t i = 0u; i < root->binding_count; ++i) {
      const size_t index = owner->templ->cell_bindings[root->first_binding + i].cell;
      JINJA_CMETA_CELL_VALUE *cell;
      JINJA_CMETA_STATUS status = jinja_cmeta_activation_cell(owner->root_activation, index, &cell);
      if (status != JINJA_CMETA_OK) return status;
      if (cell->bound) {
        status = jinja_context_append(provider, context, owner->templ->cells[index].name, &cell->value);
        if (status != JINJA_CMETA_OK) return status;
      }
    }
  }
  for (size_t i = 0u; i < provider->context->count; ++i) {
    const JINJA_CMETA_VALUE *entry = &provider->context->entries[i * 2u];
    JINJA_CMETA_STATUS status = jinja_context_append(provider, context, entry->string, entry + 1u);
    if (status != JINJA_CMETA_OK) return status;
  }
  *result = context;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_execute_range(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, size_t begin, size_t end,
    unsigned max_depth, size_t *error_offset, const JINJA_CMETA_RECURSIVE_INPUT *recurse);

/* Included metadata and instances stay alive until render cleanup. Context
 * snapshots borrow the shared fixed-address workspace; admission never resets it. */
static JINJA_CMETA_STATUS jinja_execute_template(JINJA_CMETA_PROVIDER *provider);

static JINJA_CMETA_STATUS jinja_execute_instance(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_TEMPLATE_INSTANCE *instance) {
  if (provider->shared.call_depth >= provider->shared.max_render_depth)
    return JINJA_CMETA_ERR_CAPACITY;
  JINJA_CMETA_TEMPLATE_INSTANCE *saved_instance = provider->instance;
  JINJA_CMETA_ACTIVATION *saved_activation = provider->activation;
  JINJA_CMETA_CONTEXT *saved_context = provider->context;
  const JINJA_CMETA_FUNCTION *saved_default = provider->default_function;
  JINJA_CMETA_CLOSURE *saved_caller = provider->caller;
  const JINJA_CMETA_CLOSURE *saved_block = provider->active_block;
  const JINJA_CMETA_INSTRUCTION *saved_control = provider->pending_control;
  const size_t lexical = provider->lexical_scope, scopes = provider->scope_depth;
  const size_t bindings = provider->binding_count, captures = provider->capture_depth;
  const size_t parameter = provider->default_parameter, caller_expression = provider->caller_expression;
  const int escaping = provider->autoescape;
  const int strict_undefined = provider->shared.semantics.strict_undefined;
  JINJA_CMETA_STATUS status = jinja_scope_enter(provider);
  if (status != JINJA_CMETA_OK) return status;
  provider->instance = instance;
  provider->context = &instance->root_context;
  provider->activation = NULL;
  provider->lexical_scope = 0u;
  provider->default_function = NULL;
  provider->caller = NULL;
  provider->active_block = NULL;
  provider->caller_expression = SIZE_MAX;
  provider->pending_control = NULL;
  provider->autoescape = instance->templ->autoescape;
  provider->shared.semantics.strict_undefined = instance->templ->undefined_policy == JINJA_CMETA_UNDEFINED_STRICT;
  ++provider->shared.call_depth;
  status = jinja_scope_initialize(provider, 0u, NULL);
  instance->root_activation = provider->activation;
  if (status == JINJA_CMETA_OK)
    status = jinja_execute_template(provider);
  if (status == JINJA_CMETA_OK && provider->pending_control != NULL)
    status = JINJA_CMETA_ERR_RENDER;
  jinja_record_render_error(provider, status);
  --provider->shared.call_depth;
  provider->instance = saved_instance;
  provider->activation = saved_activation;
  provider->context = saved_context;
  provider->lexical_scope = lexical;
  provider->scope_depth = scopes;
  provider->binding_count = bindings;
  provider->capture_depth = captures;
  provider->default_function = saved_default;
  provider->default_parameter = parameter;
  provider->caller = saved_caller;
  provider->active_block = saved_block;
  provider->caller_expression = caller_expression;
  provider->pending_control = saved_control;
  provider->autoescape = escaping;
  provider->shared.semantics.strict_undefined = strict_undefined;
  return status;
}

/* Cache only completed, context-free modules within this render. No borrowed
 * runtime value escapes into the environment or survives render cleanup. */
static JINJA_CMETA_STATUS jinja_load_instance(JINJA_CMETA_PROVIDER *provider,
    vstr name, int cacheable, JINJA_CMETA_TEMPLATE_INSTANCE **result) {
  JINJA_CMETA_ENV *env = provider->instance->templ->env;
  *result = NULL;
  if (env == NULL) return JINJA_CMETA_ERR_LOADER;
  if (cacheable) {
    for (JINJA_CMETA_TEMPLATE_INSTANCE *it = provider->shared.instances; it != NULL; it = it->next) {
      if (it->cacheable && it->templ->env == env && vstr_eq(it->templ->name, name)) {
        if (it->module_state != JINJA_CMETA_MODULE_READY) return JINJA_CMETA_ERR_RENDER;
        *result = it;
        return JINJA_CMETA_OK;
      }
    }
  }
  if (provider->shared.loaded_templates >= env->options.max_loaded_templates ||
      provider->shared.loaded_templates >= provider->shared.semantics.node_capacity - 1u)
    return JINJA_CMETA_ERR_CAPACITY;
  size_t bytes = 0u;
  JINJA_CMETA_ERROR detail = JINJA_CMETA_ERROR_INIT;
  JINJA_CMETA_TEMPLATE *templ = jinja_cmeta_env_load_bounded(env, name,
      env->options.max_loaded_source_bytes - provider->shared.loaded_source_bytes, &bytes, &detail);
  if (templ == NULL) {
    if (detail.status != JINJA_CMETA_ERR_NOT_FOUND) *provider->shared.error = detail;
    return detail.status;
  }
  provider->shared.loaded_source_bytes += bytes;
  JINJA_CMETA_TEMPLATE_INSTANCE *instance =
      (JINJA_CMETA_TEMPLATE_INSTANCE *)jinja_provider_zero(provider, 1u, sizeof(*instance));
  if (instance == NULL) {
    jinja_cmeta_release(templ);
    return provider->shared.status;
  }
  instance->templ = templ;
  instance->chain_root = instance;
  instance->root_context.owner = instance;
  instance->cacheable = cacheable;
  instance->next = provider->shared.instances;
  provider->shared.instances = instance;
  ++provider->shared.loaded_templates;
  *result = instance;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_instance_context(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_TEMPLATE_INSTANCE *instance) {
  JINJA_CMETA_CONTEXT *derived;
  JINJA_CMETA_STATUS status = jinja_context_derive(provider, &derived);
  if (status != JINJA_CMETA_OK) return status;
  instance->root_context = *derived;
  instance->root_context.owner = instance;
  instance->root_visible = provider->instance->root_visible;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_execute_template(JINJA_CMETA_PROVIDER *provider) {
  JINJA_CMETA_TEMPLATE_INSTANCE *instance = provider->instance;
  JINJA_CMETA_OUTPUT_GUARD guard = {
      .previous = provider->output_guard, .capture_depth = provider->capture_depth};
  provider->output_guard = &guard;
  JINJA_CMETA_STATUS status = jinja_execute_range(provider, &provider->shared.nodes[0], 0u,
      instance->templ->instruction_count, provider->shared.max_render_depth,
      provider->shared.error_offset, NULL);
  provider->output_guard = guard.previous;
  if (status == JINJA_CMETA_OK && instance->parent != NULL) {
    /* Finish child initialization before constructing the parent's live root. */
    status = jinja_instance_context(provider, instance->parent);
    if (status == JINJA_CMETA_OK) status = jinja_execute_instance(provider, instance->parent);
  }
  return status;
}

static JINJA_CMETA_STATUS jinja_execute_translation(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, const JINJA_CMETA_INSTRUCTION *instruction) {
  const JINJA_CMETA_TEMPLATE *templ = provider->instance->templ;
  const JINJA_CMETA_TRANSLATION *translation;
  JINJA_CMETA_CALL_ARGUMENT *arguments = NULL;
  JINJA_CMETA_CALL_RESULT result = {0};
  JINJA_CMETA_VALUE value = {0};
  JINJA_CMETA_NODE *node;
  JINJA_CMETA_STATUS status = JINJA_CMETA_OK;
  if (templ->env == NULL || templ->env->options.translation == NULL ||
      instruction->target >= templ->translation_count) return JINJA_CMETA_ERR_UNSUPPORTED;
  translation = &templ->translations[instruction->target];
  if (translation->first_binding > templ->translation_binding_count ||
      translation->binding_count > templ->translation_binding_count - translation->first_binding)
    return JINJA_CMETA_ERR_METADATA;
  if (translation->binding_count != 0u) {
    arguments = (JINJA_CMETA_CALL_ARGUMENT *)jinja_provider_allocate(provider,
        translation->binding_count, sizeof(*arguments));
    if (arguments == NULL) return provider->shared.status;
  }
  for (size_t i = 0u; i < translation->binding_count; ++i) {
    const JINJA_CMETA_TRANSLATION_BINDING *binding =
        &templ->translation_bindings[translation->first_binding + i];
    if (binding->name_offset > SIZE_MAX - binding->name_length ||
        binding->expression >= templ->expression_count) {
      status = JINJA_CMETA_ERR_METADATA;
      goto cleanup;
    }
    arguments[i].name = vstr_from_buf(templ->program_strings + binding->name_offset,
        binding->name_length);
    status = jinja_expression_value(provider, context, binding->expression, 0u, &value);
    if (status != JINJA_CMETA_OK) goto cleanup;
    if (provider->shared.semantics.strict_undefined && value.kind == JINJA_CMETA_VALUE_UNDEFINED) {
      status = JINJA_CMETA_ERR_RENDER;
      goto cleanup;
    }
    status = jinja_host_call_value(provider, &value, &arguments[i].value);
    if (status != JINJA_CMETA_OK) goto cleanup;
    arguments[i].descriptor = NULL;
    arguments[i].object = NULL;
  }
  status = templ->env->options.translation(templ->env->options.translation_userdata,
      vstr_from_buf(templ->program_strings + translation->context_offset,
          translation->context_length),
      vstr_from_buf(templ->program_strings + translation->singular_offset,
          translation->singular_length),
      vstr_from_buf(templ->program_strings + translation->plural_offset,
          translation->plural_length), arguments, translation->binding_count, &result);
  if (status != JINJA_CMETA_OK) {
    jinja_cmeta_error_set(provider->shared.error, status, *provider->shared.error_offset,
        "translation callback failed");
    goto cleanup;
  }
  if (result.value.kind != JINJA_CMETA_CALL_VALUE_STRING ||
      !vstr_is_valid(result.value.string) ||
      vstr_utf8_invalid_offset(result.value.string) != VSTR_NPOS) {
    status = JINJA_CMETA_ERR_METADATA;
    goto cleanup;
  }
  const size_t offset = provider->shared.slice_byte_count;
  if (jinja_concat_write(result.value.string.data, result.value.string.len, provider) != 0) {
    status = provider->shared.status;
    goto cleanup;
  }
  value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
      .string_safe = result.value.string_safe,
      .string = result.value.string.len == 0u ? vstr_from_cstr("")
          : vstr_from_buf(provider->shared.slice_bytes + offset, result.value.string.len)};
  node = jinja_provider_value_node(provider, &value, context);
  if (node == NULL) { status = provider->shared.status; goto cleanup; }
  status = jinja_dump(node, provider->autoescape && !jinja_value_is_safe(&value)
          ? jinja_output_escaped : jinja_output_verbatim, provider, provider) != 0
      ? (provider->shared.status == JINJA_CMETA_OK ? JINJA_CMETA_ERR_RENDER : provider->shared.status)
      : JINJA_CMETA_OK;
cleanup:
  jinja_cmeta_memory_drop(arguments);
  return status;
}

static JINJA_CMETA_STATUS jinja_execute_include(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, const JINJA_CMETA_INSTRUCTION *instruction) {
  if (provider->shared.call_depth >= provider->shared.max_render_depth)
    return JINJA_CMETA_ERR_CAPACITY;
  JINJA_CMETA_VALUE names;
  JINJA_CMETA_STATUS status = jinja_program_value(provider, context, instruction, &names);
  if (status != JINJA_CMETA_OK) return status;
  const int single = jinja_value_is_string(&names);
  if (names.kind == JINJA_CMETA_VALUE_UNDEFINED || names.kind == JINJA_CMETA_VALUE_NONE)
    return JINJA_CMETA_ERR_RENDER;
  if (!single) {
    status = jinja_materialize_list(provider, &names, &names);
    if (status != JINJA_CMETA_OK) return status;
  }
  const size_t count = single ? 1u : names.collection_item_count;
  for (size_t i = 0u; i < count; ++i) {
    vstr name;
    int valid = 0;
    status = jinja_lookup_string_key(provider->shared.semantics.max_string_bytes,
        single ? &names : &names.collection_values[i], &name, &valid);
    if (status != JINJA_CMETA_OK) return status;
    if (!valid) return JINJA_CMETA_ERR_RENDER;
    JINJA_CMETA_TEMPLATE_INSTANCE *instance;
    status = jinja_load_instance(provider, name, 0, &instance);
    if (status == JINJA_CMETA_ERR_NOT_FOUND) continue;
    if (status != JINJA_CMETA_OK) return status;
    if (instruction->with_context) status = jinja_instance_context(provider, instance);
    if (status == JINJA_CMETA_OK) status = jinja_execute_instance(provider, instance);
    return status;
  }
  return instruction->ignore_missing ? JINJA_CMETA_OK : JINJA_CMETA_ERR_NOT_FOUND;
}

static JINJA_CMETA_STATUS jinja_execute_reference(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, size_t pc) {
  const JINJA_CMETA_TEMPLATE *templ = provider->instance->templ;
  const JINJA_CMETA_INSTRUCTION *instruction = &templ->instructions[pc];
  JINJA_CMETA_VALUE target;
  JINJA_CMETA_STATUS status = jinja_program_value(provider, context, instruction, &target);
  if (status != JINJA_CMETA_OK) return status;
  vstr name;
  int valid = 0;
  status = jinja_lookup_string_key(provider->shared.semantics.max_string_bytes, &target, &name, &valid);
  if (status != JINJA_CMETA_OK) return status;
  if (!valid) return JINJA_CMETA_ERR_RENDER;
  const int extending = instruction->opcode == JINJA_CMETA_OP_EXTENDS;
  if (extending) {
    if (provider->instance->parent != NULL || provider->output_guard == NULL)
      return JINJA_CMETA_ERR_RENDER;
    for (JINJA_CMETA_TEMPLATE_INSTANCE *it = provider->instance->chain_root;
         it != NULL; it = it->parent)
      if (it->templ->env == templ->env && vstr_eq(it->templ->name, name))
        return JINJA_CMETA_ERR_RENDER;
  }
  JINJA_CMETA_TEMPLATE_INSTANCE *instance;
  status = jinja_load_instance(provider, name, !extending && !instruction->with_context, &instance);
  if (status != JINJA_CMETA_OK) return status;
  if (extending) {
    instance->chain_root = provider->instance->chain_root;
    provider->instance->parent = instance;
    provider->output_guard->suppress = 1;
    return JINJA_CMETA_OK;
  }
  if (instance->module_state != JINJA_CMETA_MODULE_READY) {
    if (instruction->with_context) {
      status = jinja_instance_context(provider, instance);
      if (status != JINJA_CMETA_OK) return status;
    }
    const size_t captures = provider->capture_depth, scopes = provider->scope_depth;
    const size_t bindings = provider->binding_count, lexical = provider->lexical_scope;
    JINJA_CMETA_ACTIVATION *activation = provider->activation;
    instance->module_state = JINJA_CMETA_MODULE_INITIALIZING;
    status = jinja_capture_begin(provider);
    if (status == JINJA_CMETA_OK) status = jinja_execute_instance(provider, instance);
    if (status == JINJA_CMETA_OK) {
      JINJA_CMETA_TEXT bytes = provider->shared.capture_buffers[provider->capture_stack[captures]];
      instance->module_body = vstr_from_buf(jinja_cmeta_text_data(&bytes), jinja_cmeta_text_length(&bytes));
      instance->module_value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_MODULE, .instance = instance};
      status = jinja_value_identify(provider, &instance->module_value);
      if (status == JINJA_CMETA_OK) instance->module_state = JINJA_CMETA_MODULE_READY;
    }
    provider->capture_depth = captures;
    provider->scope_depth = scopes;
    provider->binding_count = bindings;
    provider->lexical_scope = lexical;
    provider->activation = activation;
    if (status != JINJA_CMETA_OK) {
      instance->module_state = JINJA_CMETA_MODULE_FAILED;
      return status;
    }
  }
  if (instruction->flag < 0 ||
      (size_t)instruction->flag > (templ->instruction_count - pc - 1u) / 2u)
    return JINJA_CMETA_ERR_METADATA;
  for (size_t i = 0u; i < (size_t)instruction->flag; ++i) {
    const JINJA_CMETA_INSTRUCTION *source = &templ->instructions[pc + 1u + i * 2u];
    const JINJA_CMETA_INSTRUCTION *alias = source + 1;
    if (source->opcode != JINJA_CMETA_OP_IMPORT_NAME || alias->opcode != JINJA_CMETA_OP_IMPORT_NAME)
      return JINJA_CMETA_ERR_METADATA;
    const vstr binding_name = vstr_from_buf(templ->program_strings + alias->offset, alias->length);
    JINJA_CMETA_VALUE value = instance->module_value;
    if (instruction->opcode == JINJA_CMETA_OP_FROM) {
      status = jinja_module_export(instance,
          vstr_from_buf(templ->program_strings + source->offset, source->length), &value);
    }
    if (status == JINJA_CMETA_OK) status = jinja_binding_write(provider, binding_name, &value);
    if (status != JINJA_CMETA_OK) return status;
    const JINJA_CMETA_LEXICAL_SCOPE *scope = &templ->lexical_scopes[provider->lexical_scope];
    int found = 0;
    for (size_t j = 0u; j < scope->binding_count; ++j) {
      const size_t index = templ->cell_bindings[scope->first_binding + j].cell;
      if (!vstr_eq(templ->cells[index].name, binding_name)) continue;
      JINJA_CMETA_CELL_VALUE *cell;
      status = jinja_cmeta_activation_cell(provider->activation, index, &cell);
      if (status != JINJA_CMETA_OK) return status;
      cell->exported = 0;
      found = 1;
      break;
    }
    if (!found) return JINJA_CMETA_ERR_METADATA;
  }
  return JINJA_CMETA_OK;
}
/* Each immutable interval owns its loop/escape stacks. Normal returns balance
   scope/capture depths; a pending control transfers unwinding to the loop owner.
   Filter recursion is bounded by lexical nesting.
   FOR_NEXT is the only back edge; its index and node budget bound iteration. */
static JINJA_CMETA_STATUS jinja_execute_range_impl(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, size_t begin, size_t end,
    unsigned max_depth, size_t *error_offset, const JINJA_CMETA_RECURSIVE_INPUT *recurse) {
  JINJA_LOOP_FRAME loops[JINJA_CMETA_MAX_BLOCK_DEPTH];
  int escaping[JINJA_CMETA_MAX_BLOCK_DEPTH];
  const JINJA_CMETA_TEMPLATE *templ = provider->instance->templ;
  const size_t entry_scope_depth = provider->scope_depth;
  const size_t entry_capture_depth = provider->capture_depth;
  size_t pc = begin, loop_depth = 0u, escaping_depth = 0u;
  JINJA_CMETA_ACTIVATION *else_activation = NULL;
  size_t else_opener = SIZE_MAX;
  if (begin > end || end > templ->instruction_count) return JINJA_CMETA_ERR_RENDER;
  while (pc < end || provider->pending_control != NULL) {
    if (provider->pending_control != NULL) {
      const JINJA_CMETA_INSTRUCTION *control = provider->pending_control;
      if (loop_depth == 0u || loops[loop_depth - 1u].opener != control->target)
        return JINJA_CMETA_OK;
      JINJA_LOOP_FRAME *frame = &loops[loop_depth - 1u];
      const JINJA_CMETA_INSTRUCTION *header = &templ->instructions[frame->opener];
      if (provider->scope_depth < (size_t)frame->scope_depth + 1u ||
          provider->capture_depth < frame->capture_depth || escaping_depth < frame->escaping_depth)
        return JINJA_CMETA_ERR_RENDER;
      while (provider->scope_depth > (size_t)frame->scope_depth + 1u) {
        JINJA_CMETA_STATUS unwind = jinja_scope_leave(provider);
        if (unwind != JINJA_CMETA_OK) return unwind;
      }
      provider->capture_depth = frame->capture_depth;
      escaping_depth = frame->escaping_depth;
      provider->autoescape = frame->autoescape;
      provider->pending_control = NULL;
      if (control->flag) {
        JINJA_CMETA_STATUS unwind = jinja_scope_leave(provider);
        if (unwind != JINJA_CMETA_OK) return unwind;
        context = frame->parent;
        pc = frame->completed_body ? header->end : header->target;
        else_activation = frame->activation;
        else_opener = frame->opener;
        --loop_depth;
      } else {
        frame->continuing = 1u;
        pc = header->target - 1u;
      }
      if (pc < begin || pc > end) return JINJA_CMETA_ERR_RENDER;
      continue;
    }
    const JINJA_CMETA_INSTRUCTION *instruction = &templ->instructions[pc];
    JINJA_CMETA_VALUE value = {0};
    JINJA_CMETA_STATUS status;
    JINJA_CMETA_NODE *node;
    int truth = 0;
    *error_offset = instruction->source_offset;
    if (provider->shared.status != JINJA_CMETA_OK) return provider->shared.status;
    if (instruction->depth > max_depth) return JINJA_CMETA_ERR_CAPACITY;
    switch (instruction->opcode) {
    case JINJA_CMETA_OP_IMPORT:
    case JINJA_CMETA_OP_FROM:
    case JINJA_CMETA_OP_EXTENDS:
      status = jinja_execute_reference(provider, context, pc);
      if (status != JINJA_CMETA_OK) return status;
      pc += 1u + (size_t)instruction->flag * 2u;
      break;
    case JINJA_CMETA_OP_IMPORT_NAME:
      return JINJA_CMETA_ERR_METADATA;
    case JINJA_CMETA_OP_UNSUPPORTED_REFERENCE:
      return JINJA_CMETA_ERR_UNSUPPORTED;
    case JINJA_CMETA_OP_INCLUDE:
      status = jinja_execute_include(provider, context, instruction);
      if (status != JINJA_CMETA_OK) return status;
      ++pc;
      break;
    case JINJA_CMETA_OP_BLOCK: {
      const JINJA_CMETA_FUNCTION *function = &templ->functions[instruction->target];
      if (provider->instance->parent != NULL && provider->active_block == NULL) {
        pc = function->body_end;
        break;
      }
      JINJA_CMETA_CONTEXT *block_context = provider->context;
      static const JINJA_CMETA_CALL_INPUT input = {0};
      if (function->scoped) {
        status = jinja_context_derive(provider, &block_context);
        if (status != JINJA_CMETA_OK) return status;
      }
      status = jinja_block_value(provider, provider->instance->chain_root,
          vstr_from_buf(templ->program_strings + function->name_offset, function->name_length),
          block_context, &value);
      if (status != JINJA_CMETA_OK) return status;
      status = jinja_invoke_function(provider, value.callable.closure, &input, NULL);
      if (status != JINJA_CMETA_OK) return status;
      pc = function->body_end;
      break;
    }
    case JINJA_CMETA_OP_FUNCTION: {
      status = jinja_function_value(provider, instruction->target, &value);
      if (status != JINJA_CMETA_OK) return status;
      const JINJA_CMETA_FUNCTION *function = &templ->functions[instruction->target];
      if (function->call_expression == SIZE_MAX) {
        status = jinja_binding_write(provider,
            vstr_from_buf(templ->program_strings + function->name_offset, function->name_length), &value);
      } else {
        JINJA_CMETA_CLOSURE *saved_caller = provider->caller;
        size_t saved_expression = provider->caller_expression;
        provider->caller = value.callable.closure;
        provider->caller_expression = function->call_expression;
        status = jinja_expression_value(provider, context, function->call_expression, 0u, &value);
        provider->caller = saved_caller;
        provider->caller_expression = saved_expression;
        if (status == JINJA_CMETA_OK) {
          node = jinja_provider_value_node(provider, &value, context);
          if (node == NULL) return provider->shared.status;
          if (jinja_dump(node, provider->autoescape && !jinja_value_is_safe(&value)
                  ? jinja_output_escaped : jinja_output_verbatim, provider, provider) != 0)
            return provider->shared.status == JINJA_CMETA_OK ? JINJA_CMETA_ERR_RENDER : provider->shared.status;
        }
      }
      if (status != JINJA_CMETA_OK) return status;
      pc = function->body_end;
      break;
    }
    case JINJA_CMETA_OP_TEXT:
      if (jinja_output_verbatim(templ->program_strings + instruction->offset,
                                 instruction->length, provider) != 0)
        return provider->shared.status == JINJA_CMETA_OK ? JINJA_CMETA_ERR_RENDER : provider->shared.status;
      ++pc;
      break;
    case JINJA_CMETA_OP_OUTPUT:
      if (jinja_output_suppressed(provider)) { ++pc; break; }
      status = jinja_program_value(provider, context, instruction, &value);
      if (status != JINJA_CMETA_OK) return status;
      if (provider->shared.semantics.strict_undefined && value.kind == JINJA_CMETA_VALUE_UNDEFINED)
        return JINJA_CMETA_ERR_RENDER;
      if (value.kind == JINJA_CMETA_VALUE_MODULE) {
        if (value.instance == NULL || value.instance->module_state != JINJA_CMETA_MODULE_READY)
          return JINJA_CMETA_ERR_METADATA;
        if (jinja_output_verbatim(value.instance->module_body.data,
                value.instance->module_body.len, provider) != 0)
          return provider->shared.status == JINJA_CMETA_OK ? JINJA_CMETA_ERR_RENDER : provider->shared.status;
        ++pc;
        break;
      }
      node = jinja_provider_value_node(provider, &value, context);
      if (node == NULL) return provider->shared.status;
      if (jinja_dump(node, provider->autoescape && !jinja_value_is_safe(&value)
                              ? jinja_output_escaped : jinja_output_verbatim,
                      provider, provider) != 0)
        return provider->shared.status == JINJA_CMETA_OK ? JINJA_CMETA_ERR_RENDER : provider->shared.status;
      ++pc;
      break;
    case JINJA_CMETA_OP_EVALUATE:
      status = jinja_program_value(provider, context, instruction, &value);
      if (status != JINJA_CMETA_OK) return status;
      ++pc;
      break;
    case JINJA_CMETA_OP_TRANSLATE:
      if (!jinja_output_suppressed(provider)) {
        status = jinja_execute_translation(provider, context, instruction);
        if (status != JINJA_CMETA_OK) return status;
      }
      ++pc;
      break;
    case JINJA_CMETA_OP_TEST:
      status = jinja_program_value(provider, context, instruction, &value);
      if (status == JINJA_CMETA_OK) status = jinja_value_truthy(provider, &value, &truth);
      if (status != JINJA_CMETA_OK) return status;
      pc = (truth != instruction->flag) ? pc + 1u : instruction->target;
      break;
    case JINJA_CMETA_OP_AUTOESCAPE_BEGIN:
      if (escaping_depth == JINJA_CMETA_MAX_BLOCK_DEPTH) return JINJA_CMETA_ERR_CAPACITY;
      status = jinja_program_value(provider, context, instruction, &value);
      if (status == JINJA_CMETA_OK) status = jinja_value_truthy(provider, &value, &truth);
      if (status != JINJA_CMETA_OK) return status;
      status = jinja_scope_enter(provider);
      if (status == JINJA_CMETA_OK) status = jinja_scope_at(provider, pc, JINJA_CMETA_SCOPE_BODY, NULL);
      if (status != JINJA_CMETA_OK) return status;
      escaping[escaping_depth++] = provider->autoescape;
      provider->autoescape = truth != instruction->flag;
      ++pc;
      break;
    case JINJA_CMETA_OP_AUTOESCAPE_END:
      if (escaping_depth == 0u) return JINJA_CMETA_ERR_RENDER;
      status = jinja_scope_leave(provider);
      if (status != JINJA_CMETA_OK) return status;
      provider->autoescape = escaping[--escaping_depth];
      ++pc;
      break;
    case JINJA_CMETA_OP_JUMP:
      pc = instruction->target;
      break;
    case JINJA_CMETA_OP_LOOP_CONTROL:
      provider->pending_control = instruction;
      continue;
    case JINJA_CMETA_OP_ASSIGN:
      status = jinja_program_value(provider, context, instruction, &value);
      if (status == JINJA_CMETA_OK)
        status = jinja_binding_write(provider,
            vstr_from_buf(templ->program_strings + instruction->offset, instruction->length), &value);
      if (status != JINJA_CMETA_OK) return status;
      ++pc;
      break;
    case JINJA_CMETA_OP_ASSIGN_ATTRIBUTE:
    case JINJA_CMETA_OP_UNPACK:
      status = jinja_namespace_guard(provider, pc);
      if (status == JINJA_CMETA_OK) status = jinja_program_value(provider, context, instruction, &value);
      if (status == JINJA_CMETA_OK) status = jinja_unpack_assignment(provider, context, &pc, &value);
      if (status != JINJA_CMETA_OK) return status;
      break;
    case JINJA_CMETA_OP_FILTER_BEGIN:
      if (instruction->end <= pc || instruction->end >= end ||
          templ->instructions[instruction->end].opcode != JINJA_CMETA_OP_FILTER_END ||
          templ->instructions[instruction->end].target != pc)
        return JINJA_CMETA_ERR_RENDER;
      status = jinja_capture_begin(provider);
      if (status == JINJA_CMETA_OK) status = jinja_scope_at(provider, pc, JINJA_CMETA_SCOPE_BODY, NULL);
      if (status != JINJA_CMETA_OK) return status;
      status = jinja_execute_range(provider, context, pc + 1u, instruction->end,
                                   max_depth, error_offset, NULL);
      if (status != JINJA_CMETA_OK) return status;
      if (provider->pending_control != NULL) continue;
      *error_offset = templ->instructions[instruction->end].source_offset;
      status = jinja_filter_end(provider, context, pc);
      if (status != JINJA_CMETA_OK) return status;
      pc = instruction->end + 1u;
      break;
    case JINJA_CMETA_OP_FILTER_END:
      return JINJA_CMETA_ERR_RENDER;
    case JINJA_CMETA_OP_CAPTURE_BEGIN:
      status = jinja_capture_begin(provider);
      if (status == JINJA_CMETA_OK) status = jinja_scope_at(provider, pc, JINJA_CMETA_SCOPE_BODY, NULL);
      if (status != JINJA_CMETA_OK) return status;
      pc = instruction->end;
      break;
    case JINJA_CMETA_OP_CAPTURE_END:
      status = jinja_capture_end(provider, context, instruction->target);
      if (status != JINJA_CMETA_OK) return status;
      ++pc;
      break;
    case JINJA_CMETA_OP_WITH_BEGIN:
      status = jinja_with_begin(provider, context, &pc);
      if (status != JINJA_CMETA_OK) return status;
      break;
    case JINJA_CMETA_OP_SCOPE_BEGIN:
    case JINJA_CMETA_OP_SCOPE_END:
      status = instruction->opcode == JINJA_CMETA_OP_SCOPE_BEGIN
                   ? jinja_scope_enter(provider) : jinja_scope_leave(provider);
      if (status == JINJA_CMETA_OK && instruction->opcode == JINJA_CMETA_OP_SCOPE_BEGIN) {
        status = else_activation != NULL && else_opener == instruction->target
            ? jinja_scope_load(provider, jinja_scope_index(provider, instruction->target, JINJA_CMETA_SCOPE_ELSE),
                else_activation)
            : jinja_scope_at(provider, instruction->target, JINJA_CMETA_SCOPE_ELSE, NULL);
        else_activation = NULL;
        else_opener = SIZE_MAX;
      }
      if (status != JINJA_CMETA_OK) return status;
      ++pc;
      break;
    case JINJA_CMETA_OP_FOR_BEGIN: {
      else_activation = NULL;
      else_opener = SIZE_MAX;
      JINJA_CMETA_NODE *child;
      if (loop_depth == JINJA_CMETA_MAX_BLOCK_DEPTH) return JINJA_CMETA_ERR_CAPACITY;
      if (recurse != NULL && pc == begin) {
        value = *recurse->value;
        status = JINJA_CMETA_OK;
      } else status = jinja_program_value(provider, context, instruction, &value);
      if (status != JINJA_CMETA_OK) return status;
      if (value.kind == JINJA_CMETA_VALUE_UNDEFINED) {
        pc = instruction->target;
        break;
      }
      if (jinja_value_is_string(&value)) {
        /* Iteration yields plain Unicode characters, including for Markup.
         * Reuse the bounded linear decoder and its render-owned views. */
        status = jinja_materialize_list(provider, &value, &value);
        if (status != JINJA_CMETA_OK) return status;
      }
      if (value.kind == JINJA_CMETA_VALUE_LOOP) {
        status = jinja_create_iterator(provider, &value, JINJA_CMETA_ITERATOR_LOOP, &value);
        if (status != JINJA_CMETA_OK) return status;
      }
      if (!jinja_value_is_container(value.kind) && value.kind != JINJA_CMETA_VALUE_RANGE &&
          value.kind != JINJA_CMETA_VALUE_ITERATOR &&
          !(value.kind == JINJA_CMETA_VALUE_BORROWED &&
            (jinja_is_collection_desc(value.borrowed.desc) ||
             jinja_is_map_desc(value.borrowed.desc))))
        return JINJA_CMETA_ERR_RENDER;
      node = jinja_provider_value_node(provider, &value, context);
      if (node == NULL) return provider->shared.status;
      node->collection_cursor = NULL;
      node->loop_alias = templ->expressions[instruction->expression].loop_alias;
      if (instruction->flag || instruction->recursive) {
        JINJA_CMETA_NODE *filtered = instruction->flag ? jinja_provider_reserve(provider) : node;
        if (filtered == NULL) return provider->shared.status;
        JINJA_CMETA_LOOP_STATE *filter = (JINJA_CMETA_LOOP_STATE *)jinja_provider_zero(provider, 1u, sizeof(*filter));
        if (filter == NULL) return provider->shared.status;
        *filter = (JINJA_CMETA_LOOP_STATE){.next = provider->shared.loop_states,
            .instance = provider->instance, .template_context = provider->context,
            .activation = provider->activation,
            .lexical_scope = provider->lexical_scope,
            .source = instruction->flag ? node : NULL,
            .opener = pc,
            .autoescape = provider->autoescape, .context = context,
            .recursive_depth = recurse != NULL && pc == begin ? recurse->caller->recursive_depth + 1u : 0u};
        provider->shared.loop_states = filter;
        filtered->loop_state = filter;
        filtered->parent = context;
        filtered->loop_alias = node->loop_alias;
        node = filtered;
      }
      child = jinja_loop_advance(provider, node);
      if (provider->shared.status != JINJA_CMETA_OK) return provider->shared.status;
      if (child == NULL) {
        else_activation = NULL;
        else_opener = pc;
        pc = instruction->target;
        break;
      }
      loops[loop_depth++] = (JINJA_LOOP_FRAME){.sequence = node, .parent = context, .opener = pc,
          .scope_depth = (uint8_t)provider->scope_depth, .capture_depth = (uint8_t)provider->capture_depth,
          .escaping_depth = (uint8_t)escaping_depth, .autoescape = (uint8_t)provider->autoescape};
      context = child;
      status = jinja_scope_enter(provider);
      if (status == JINJA_CMETA_OK) status = jinja_scope_at(provider, pc, JINJA_CMETA_SCOPE_BODY, NULL);
      if (status == JINJA_CMETA_OK) status = jinja_loop_bind(provider, child);
      if (status != JINJA_CMETA_OK) return status;
      loops[loop_depth - 1u].activation = provider->activation;
      loops[loop_depth - 1u].lexical_scope = provider->lexical_scope;
      value = jinja_value_from_node(child);
      ++pc;
      status = jinja_unpack_assignment(provider, context, &pc, &value);
      if (status != JINJA_CMETA_OK) return status;
      break;
    }
    case JINJA_CMETA_OP_FOR_NEXT: {
      JINJA_LOOP_FRAME *frame;
      if (loop_depth == 0u) return JINJA_CMETA_ERR_RENDER;
      frame = &loops[loop_depth - 1u];
      if (frame->opener != instruction->target) return JINJA_CMETA_ERR_RENDER;
      if (!frame->continuing) frame->completed_body = 1u;
      frame->continuing = 0u;
      if (frame->sequence->loop_current == NULL) return JINJA_CMETA_ERR_RENDER;
      status = jinja_scope_leave(provider);
      if (status != JINJA_CMETA_OK) return status;
      node = jinja_loop_advance(provider, frame->sequence);
      if (provider->shared.status != JINJA_CMETA_OK) return provider->shared.status;
      if (node != NULL) {
        context = node;
        status = jinja_scope_enter(provider);
        if (status == JINJA_CMETA_OK && frame->activation != NULL)
          status = jinja_scope_load(provider, frame->lexical_scope, frame->activation);
        if (status == JINJA_CMETA_OK) status = jinja_loop_bind(provider, node);
        if (status != JINJA_CMETA_OK) return status;
        value = jinja_value_from_node(node);
        pc = frame->opener + 1u;
        status = jinja_unpack_assignment(provider, context, &pc, &value);
        if (status != JINJA_CMETA_OK) return status;
      } else {
        context = frame->parent;
        --loop_depth;
        pc = frame->completed_body ? instruction->end : templ->instructions[frame->opener].target;
        else_activation = frame->activation;
        else_opener = frame->opener;
      }
      break;
    }
    default:
      return JINJA_CMETA_ERR_RENDER;
    }
    if (pc < begin || pc > end) return JINJA_CMETA_ERR_RENDER;
  }
  return loop_depth == 0u && escaping_depth == 0u &&
                 provider->scope_depth == entry_scope_depth &&
                 provider->capture_depth == entry_capture_depth
             ? JINJA_CMETA_OK : JINJA_CMETA_ERR_RENDER;
}

/* Reentry borrows the caller's diagnostic cursor. Successful children restore it;
 * failed children leave the innermost failing instruction visible while unwinding. */
static JINJA_CMETA_STATUS jinja_execute_range(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, size_t begin, size_t end,
    unsigned max_depth, size_t *error_offset, const JINJA_CMETA_RECURSIVE_INPUT *recurse) {
  const size_t caller_offset = *error_offset;
  JINJA_CMETA_STATUS status = jinja_execute_range_impl(provider, context, begin, end,
      max_depth, error_offset, recurse);
  if (status == JINJA_CMETA_OK) *error_offset = caller_offset;
  else jinja_record_render_error(provider, status);
  return status;
}

static JINJA_CMETA_STATUS jinja_macro_parameters(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_FUNCTION *function, const JINJA_CMETA_CALL_INPUT *input) {
  unsigned char used[JINJA_CMETA_MAX_COMPILED_EXPRESSIONS] = {0};
  JINJA_CMETA_STATUS status;
  const JINJA_CMETA_TEMPLATE *templ = provider->instance->templ;
  int explicit_caller = 0;
  if (input->positional > function->parameter_count && !function->accepts_varargs)
    return JINJA_CMETA_ERR_RENDER;
  for (size_t i = 0u; i < function->parameter_count; ++i) {
    const JINJA_CMETA_PARAMETER *parameter = &templ->parameters[function->first_parameter + i];
    vstr name = vstr_from_buf(templ->program_strings + parameter->name_offset, parameter->name_length);
    explicit_caller |= jinja_name_equal(name.data, name.len, "caller");
    const JINJA_CMETA_VALUE *argument = i < input->positional ? &input->values[i] : NULL;
    for (size_t j = input->positional; i >= input->positional && j < input->count; ++j) {
      if (name.len != input->keywords[j].len || memcmp(name.data, input->keywords[j].data, name.len) != 0)
        continue;
      if (argument != NULL) return JINJA_CMETA_ERR_RENDER;
      argument = &input->values[j];
      used[j] = 1u;
    }
    if (argument != NULL) {
      status = jinja_binding_write(provider, name, argument);
      if (status != JINJA_CMETA_OK) return status;
    }
  }
  if (function->uses_caller && !explicit_caller) {
    JINJA_CMETA_VALUE injected = {0};
    for (size_t j = input->positional; j < input->count; ++j) {
      if (used[j] || !jinja_name_equal(input->keywords[j].data, input->keywords[j].len, "caller")) continue;
      injected = input->values[j];
      if (injected.kind == JINJA_CMETA_VALUE_NONE) injected = (JINJA_CMETA_VALUE){0};
      used[j] = 1u;
    }
    status = jinja_binding_write(provider, vstr_from_cstr("caller"), &injected);
    if (status != JINJA_CMETA_OK) return status;
  }
  JINJA_CMETA_VALUE kwargs = {0};
  if (function->accepts_kwargs) {
    status = jinja_build_mapping(provider, NULL, 0u,
        JINJA_CMETA_EXPRESSION_DICT_CALL, 0u, &kwargs, NULL);
    if (status != JINJA_CMETA_OK) return status;
  }
  for (size_t j = input->positional; j < input->count; ++j) {
    if (used[j]) continue;
    if (!function->accepts_kwargs) return JINJA_CMETA_ERR_RENDER;
    JINJA_CMETA_VALUE key = {.kind = JINJA_CMETA_VALUE_STRING, .string = input->keywords[j]};
    status = jinja_dict_snapshot_write(provider, &kwargs, &key, &input->values[j]);
    if (status != JINJA_CMETA_OK) return status;
  }
  if (function->accepts_kwargs) {
    status = jinja_binding_write(provider, vstr_from_cstr("kwargs"), &kwargs);
    if (status != JINJA_CMETA_OK) return status;
  }
  if (function->accepts_varargs) {
    size_t count = input->positional > function->parameter_count
        ? input->positional - function->parameter_count : 0u;
    size_t offset = provider->shared.collection_value_count;
    if (offset > jinja_value_slot_limit(provider) || count > jinja_value_slot_limit(provider) - offset)
      return JINJA_CMETA_ERR_CAPACITY;
    status = jinja_ensure_collection_storage(provider, count);
    if (status != JINJA_CMETA_OK) return status;
    if (count != 0u) memcpy(jinja_cmeta_values_at(&provider->shared.values, offset),
        input->values + function->parameter_count, count * sizeof(*input->values));
    provider->shared.collection_value_count += count;
    JINJA_CMETA_VALUE varargs = {.kind = JINJA_CMETA_VALUE_TUPLE, .collection_item_count = count,
        .collection_values = count ? jinja_cmeta_values_at(&provider->shared.values, offset) : NULL};
    status = jinja_binding_write(provider, vstr_from_cstr("varargs"), &varargs);
    if (status != JINJA_CMETA_OK) return status;
  }
  /* All parameters exist before evaluating defaults. Explicit Undefined is
   * bound, whereas missing parameters are materialized in declaration order. */
  for (size_t i = 0u; i < function->parameter_count; ++i) {
    const JINJA_CMETA_PARAMETER *parameter = &templ->parameters[function->first_parameter + i];
    vstr name = vstr_from_buf(templ->program_strings + parameter->name_offset, parameter->name_length);
    const JINJA_CMETA_CELL_BINDING *binding = jinja_lexical_binding(provider, name, 1);
    JINJA_CMETA_CELL_VALUE *cell;
    if (binding == NULL) return JINJA_CMETA_ERR_METADATA;
    status = jinja_cmeta_activation_cell(provider->activation, binding->cell, &cell);
    if (status != JINJA_CMETA_OK) return status;
    if (cell->bound && cell->value.kind != JINJA_CMETA_VALUE_MISSING) continue;
    JINJA_CMETA_VALUE value = {0};
    if (parameter->default_expression != SIZE_MAX) {
      provider->default_function = function;
      provider->default_parameter = i;
      status = jinja_expression_value(provider, &provider->shared.nodes[0], parameter->default_expression, 0u, &value);
      provider->default_function = NULL;
      if (status != JINJA_CMETA_OK) return status;
    }
    *cell = (JINJA_CMETA_CELL_VALUE){.bound = 1, .value = value};
  }
  return JINJA_CMETA_OK;
}

/* A NULL result streams a statement block; callable invocations capture once. */
static JINJA_CMETA_STATUS jinja_invoke_function(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_CLOSURE *closure, const JINJA_CMETA_CALL_INPUT *input,
    JINJA_CMETA_VALUE *value) {
  if (closure == NULL || closure->instance == NULL ||
      closure->function >= closure->instance->templ->function_count)
    return JINJA_CMETA_ERR_METADATA;
  if (provider->shared.call_depth >= provider->shared.max_render_depth) return JINJA_CMETA_ERR_CAPACITY;
  const JINJA_CMETA_FUNCTION *function = &closure->instance->templ->functions[closure->function];
  if (function->is_block && (input->count != 0u || function->required)) return JINJA_CMETA_ERR_RENDER;
  const JINJA_CMETA_CLOSURE *saved_block = provider->active_block;
  JINJA_CMETA_TEMPLATE_INSTANCE *saved_instance = provider->instance;
  JINJA_CMETA_ACTIVATION *saved_activation = provider->activation;
  JINJA_CMETA_CONTEXT *saved_context = provider->context;
  size_t saved_lexical = provider->lexical_scope, scopes = provider->scope_depth;
  size_t bindings = provider->binding_count, captures = provider->capture_depth;
  int escaping = provider->autoescape;
  JINJA_CMETA_CLOSURE *saved_caller = provider->caller;
  const JINJA_CMETA_FUNCTION *saved_default = provider->default_function;
  size_t saved_parameter = provider->default_parameter;
  provider->default_function = NULL;
  provider->caller = NULL;
  provider->active_block = function->is_block ? closure : NULL;
  provider->instance = closure->instance;
  provider->context = closure->context;
  ++provider->shared.call_depth;
  JINJA_CMETA_STATUS status = value != NULL ? jinja_capture_begin(provider) : jinja_scope_enter(provider);
  if (status != JINJA_CMETA_OK) goto restore;
  status = jinja_scope_initialize(provider, function->scope, closure->activation);
  if (status != JINJA_CMETA_OK) goto restore;
  provider->autoescape = function->is_block
      ? closure->instance->templ->autoescape
      : closure->autoescape;
  if (!function->is_block) {
    status = jinja_macro_parameters(provider, function, input);
    if (status != JINJA_CMETA_OK) goto restore;
  }
  status = jinja_execute_range(provider, &provider->shared.nodes[0], function->body_begin, function->body_end,
      provider->shared.max_render_depth, provider->shared.error_offset, NULL);
  if (status == JINJA_CMETA_OK && value != NULL) {
    JINJA_CMETA_TEXT bytes = provider->shared.capture_buffers[provider->capture_stack[captures]];
    *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
        .string = vstr_from_buf(jinja_cmeta_text_data(&bytes), jinja_cmeta_text_length(&bytes)), .string_safe = escaping};
  }
restore:
  jinja_record_render_error(provider, status);
  provider->active_block = saved_block;
  /* Function locals may be captured by an escaped inner function. Only restore
   * dynamic visibility here; the render store retains the defining activation. */
  provider->instance = saved_instance;
  provider->activation = saved_activation;
  provider->context = saved_context;
  provider->lexical_scope = saved_lexical;
  provider->scope_depth = scopes;
  provider->binding_count = bindings;
  provider->capture_depth = captures;
  provider->autoescape = escaping;
  provider->caller = saved_caller;
  provider->default_function = saved_default;
  provider->default_parameter = saved_parameter;
  --provider->shared.call_depth;
  return status;
}

static JINJA_CMETA_STATUS jinja_invoke_loop(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *sequence, const JINJA_CMETA_CALL_INPUT *call, JINJA_CMETA_VALUE *value) {
  if (sequence == NULL || call->count != 1u || (call->positional == 0u &&
      !jinja_name_equal(call->keywords[0].data, call->keywords[0].len, "iterable")))
    return JINJA_CMETA_ERR_RENDER;
  JINJA_CMETA_VALUE argument;
  JINJA_CMETA_STATUS status;
  const JINJA_CMETA_LOOP_STATE *state = sequence->loop_state;
  if (state == NULL || state->instance == NULL ||
      state->opener >= state->instance->templ->instruction_count ||
      !state->instance->templ->instructions[state->opener].recursive) return JINJA_CMETA_ERR_RENDER;
  if (state->recursive_depth + 1u >= provider->shared.max_render_depth ||
      provider->shared.call_depth >= provider->shared.max_render_depth - 1u) return JINJA_CMETA_ERR_CAPACITY;
  argument = call->values[0];
  size_t scopes = provider->scope_depth;
  size_t bindings = provider->binding_count;
  size_t captures = provider->capture_depth;
  JINJA_CMETA_TEMPLATE_INSTANCE *saved_instance = provider->instance;
  JINJA_CMETA_ACTIVATION *saved_activation = provider->activation;
  JINJA_CMETA_CONTEXT *saved_context = provider->context;
  size_t saved_lexical = provider->lexical_scope;
  int escaping = provider->autoescape;
  const JINJA_CMETA_FUNCTION *saved_default = provider->default_function;
  size_t saved_parameter = provider->default_parameter;
  provider->default_function = NULL;
  ++provider->shared.call_depth;
  status = jinja_capture_begin(provider);
  if (status != JINJA_CMETA_OK) goto restore;
  provider->activation = state->activation;
  provider->instance = state->instance;
  provider->context = state->template_context;
  provider->lexical_scope = state->lexical_scope;
  provider->autoescape = state->autoescape;
  JINJA_CMETA_RECURSIVE_INPUT input = {&argument, state};
  status = jinja_execute_range(provider, state->context, state->opener,
      provider->instance->templ->instructions[state->opener].end, provider->shared.max_render_depth,
      provider->shared.error_offset, &input);
  if (status == JINJA_CMETA_OK) {
    JINJA_CMETA_TEXT bytes = provider->shared.capture_buffers[provider->capture_stack[captures]];
    *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
        .string = vstr_from_buf(jinja_cmeta_text_data(&bytes), jinja_cmeta_text_length(&bytes)), .string_safe = state->autoescape};
  }
restore:
  jinja_record_render_error(provider, status);
  --provider->shared.call_depth;
  provider->autoescape = escaping;
  provider->instance = saved_instance;
  provider->activation = saved_activation;
  provider->context = saved_context;
  provider->lexical_scope = saved_lexical;
  provider->capture_depth = captures;
  provider->scope_depth = scopes;
  provider->binding_count = bindings;
  provider->default_function = saved_default;
  provider->default_parameter = saved_parameter;
  return status;
}

static JINJA_CMETA_STATUS jinja_evaluate_recursive_loop(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, const JINJA_CMETA_EXPRESSION_NODE *expression,
    size_t expression_index, size_t depth, JINJA_CMETA_VALUE *value, JINJA_CMETA_VALUE *arguments) {
  const JINJA_CMETA_VALUE *bound_loop = jinja_binding_find(provider, vstr_from_cstr("loop"));
  if (provider->shared.status != JINJA_CMETA_OK) return provider->shared.status;
  const JINJA_CMETA_NODE *loop = bound_loop != NULL && bound_loop->kind == JINJA_CMETA_VALUE_LOOP &&
      bound_loop->loop != NULL ? bound_loop->loop->loop_current : jinja_nearest_loop_node(context);
  JINJA_CMETA_STATUS status;
  if (expression->first_collection_item > provider->instance->templ->collection_item_count ||
      expression->collection_item_count > provider->instance->templ->collection_item_count - expression->first_collection_item)
    return JINJA_CMETA_ERR_RENDER;
  JINJA_CMETA_CALL_INPUT call = {0};
  status = jinja_collect_call_input(provider, context, expression, expression_index, depth, arguments, &call);
  if (status != JINJA_CMETA_OK) return status;
  if (loop == NULL || (bound_loop != NULL && bound_loop->kind != JINJA_CMETA_VALUE_LOOP))
    return JINJA_CMETA_ERR_RENDER;
  return jinja_invoke_loop(provider, loop->loop_sequence, &call, value);
}

static JINJA_CMETA_RENDER_OPTIONS jinja_render_options(const JINJA_CMETA_RENDER_OPTIONS *options) {
  JINJA_CMETA_RENDER_OPTIONS result = JINJA_CMETA_RENDER_OPTIONS_INIT;
  if (options != NULL) result = *options;
  if (result.max_nodes == 0u) result.max_nodes = JINJA_CMETA_DEFAULT_MAX_NODES;
  if (result.max_string_bytes == 0u) result.max_string_bytes = JINJA_CMETA_DEFAULT_MAX_STRING_BYTES;
  if (result.max_render_depth == 0u) result.max_render_depth = JINJA_CMETA_MAX_BLOCK_DEPTH;
  if (result.max_value_visits == 0u) result.max_value_visits = JINJA_CMETA_DEFAULT_MAX_VALUE_VISITS;
  if (result.max_value_depth == 0u) result.max_value_depth = JINJA_CMETA_MAX_VALUE_DEPTH;
  return result;
}

/* The scope owns every render allocation; all borrowed values die before the
 * retained templates. This also covers workspace allocation failures. */
static cmeta_status jinja_provider_init(void *storage) {
  memset(storage, 0, sizeof(JINJA_CMETA_PROVIDER));
  return CMETA_OK;
}

static void jinja_provider_destroy(void *storage) {
  JINJA_CMETA_PROVIDER *provider = (JINJA_CMETA_PROVIDER *)storage;
  if (provider->shared.field_name.bytes != NULL)
    jinja_cmeta_text_destroy(&provider->shared.field_name);
  for (size_t i = 0u; i < provider->shared.capture_count; ++i) jinja_cmeta_text_destroy(&provider->shared.capture_buffers[i]);
  while (provider->shared.closures != NULL) {
    JINJA_CMETA_CLOSURE *closure = provider->shared.closures;
    provider->shared.closures = closure->next;
    jinja_cmeta_memory_drop(closure);
  }
  jinja_cmeta_cells_destroy(&provider->shared.cells);
  while (provider->shared.helpers != NULL) {
    JINJA_CMETA_HELPER *helper = provider->shared.helpers;
    provider->shared.helpers = helper->next;
    jinja_cmeta_memory_drop(helper);
  }
  while (provider->shared.contexts != NULL) {
    JINJA_CMETA_CONTEXT *context = provider->shared.contexts;
    provider->shared.contexts = context->next;
    jinja_cmeta_memory_drop(context);
  }
  jinja_iterator_owner_destroy(&provider->shared.iterator_owner);
  jinja_cmeta_memory_drop(provider->shared.capture_buffers);
  jinja_cmeta_memory_drop(provider->shared.slice_bytes);
  while (provider->shared.loop_states != NULL) {
    JINJA_CMETA_LOOP_STATE *filter = provider->shared.loop_states;
    provider->shared.loop_states = filter->next;
    jinja_cmeta_memory_drop(filter);
  }
  for (size_t i = 0u; i < vec_size(vec_alloc_view(provider->shared.collection_cursors)); ++i) {
    JINJA_CMETA_COLLECTION_CURSOR *cursor = *(JINJA_CMETA_COLLECTION_CURSOR **)
        vec_alloc_at(provider->shared.collection_cursors, i);
    jinja_cmeta_memory_drop(cursor);
  }
  vec_alloc_destroy(provider->shared.collection_cursors);
  jinja_cmeta_memory_drop(provider->shared.bindings);
  jinja_cmeta_values_destroy(&provider->shared.values);
  jinja_cmeta_memory_drop(provider->shared.changed_values);
  jinja_cmeta_memory_drop(provider->shared.call_arguments);
  jinja_cmeta_memory_drop(provider->shared.nodes);
  while (provider->shared.instances != NULL) {
    JINJA_CMETA_TEMPLATE_INSTANCE *instance = provider->shared.instances;
    provider->shared.instances = instance->next;
    jinja_cmeta_release((JINJA_CMETA_TEMPLATE *)instance->templ);
    jinja_cmeta_memory_drop(instance);
  }
  memset(provider, 0, sizeof(*provider));
}

static const cmeta_type_identity jinja_provider_identity =
    CMETA_TYPE_ID_ATOM_INIT("jinja.render.provider");
static const cmeta_type_desc jinja_provider_type = {
    .name = "JINJA_CMETA_PROVIDER", .size = sizeof(JINJA_CMETA_PROVIDER),
    .align = _Alignof(JINJA_CMETA_PROVIDER), .kind = CMETA_T_OBJECT,
    .identity = &jinja_provider_identity};
static const cmeta_data_construct_ops jinja_provider_lifecycle = {
    .struct_size = sizeof(cmeta_data_construct_ops),
    .abi_version = CMETA_DATA_CONSTRUCT_OPS_ABI_VERSION,
    .storage_type = &jinja_provider_type,
    .init_zero = jinja_provider_init, .restore_zero = jinja_provider_destroy,
    .flags = CMETA_LIFECYCLE_INIT_NOFAIL | CMETA_LIFECYCLE_TRIVIAL_ZERO};
CMETA_DEFINE_STATIC_LIFECYCLE(JINJA_CMETA_PROVIDER, jinja_provider_lifecycle,
    CMETA_LIFECYCLE_INIT_NOFAIL | CMETA_LIFECYCLE_TRIVIAL_ZERO);

static JINJA_CMETA_STATUS jinja_render_owned(JINJA_CMETA_PROVIDER *provider,
                                      const JINJA_CMETA_TEMPLATE *templ,
                                      const cmeta_data_desc *root_desc, const void *root,
                                      const JINJA_CMETA_RENDER_OPTIONS *options,
                                      const JINJA_CMETA_RENDERER *renderer, void *renderer_data,
                                      const JINJA_CMETA_RUNTIME_CONFIG *config,
                                      JINJA_CMETA_MEMORY *memory,
                                      JINJA_CMETA_ERROR *error) {
  JINJA_CMETA_RENDER_OPTIONS resolved = jinja_render_options(options);
  JINJA_CMETA_TEMPLATE_INSTANCE root_instance = {.templ = templ, .root_visible = 1};
  root_instance.chain_root = &root_instance;
  root_instance.root_context.owner = &root_instance;
  provider->instance = &root_instance;
  provider->shared.memory = memory;
  provider->shared.values.memory = provider->shared.memory;
  JINJA_CMETA_ERROR detail = JINJA_CMETA_ERROR_INIT;
  if (error == NULL) error = &detail;
  provider->shared.error = error;
  size_t error_offset = 0u;
  const size_t max_values = config != NULL ? config->max_values : JINJA_CMETA_DEFAULT_MAX_VALUES;
  const size_t max_cells = config != NULL ? config->max_cells : JINJA_CMETA_DEFAULT_MAX_CELLS;
  const size_t max_activations = config != NULL ? config->max_activations : resolved.max_nodes;

  jinja_cmeta_error_clear(error);
  if (templ != NULL) jinja_cmeta_error_name(error, templ->name);
  if (resolved.max_value_depth > JINJA_CMETA_MAX_VALUE_DEPTH) {
    jinja_cmeta_error_set(error, JINJA_CMETA_ERR_INVALID_ARGUMENT, 0u,
        "max_value_depth exceeds the supported traversal stack bound");
    return JINJA_CMETA_ERR_INVALID_ARGUMENT;
  }
  if (templ == NULL || templ->program_strings == NULL || root == NULL || renderer == NULL ||
      renderer->write == NULL ||
      !cmeta_data_desc_valid(root_desc)) {
    jinja_cmeta_error_set(error, JINJA_CMETA_ERR_INVALID_ARGUMENT, 0u,
                          "render requires a template, renderer, and valid root metadata");
    return JINJA_CMETA_ERR_INVALID_ARGUMENT;
  }
  if (resolved.max_nodes > SIZE_MAX / sizeof(*provider->shared.nodes) ||
      resolved.max_nodes > SIZE_MAX / sizeof(*provider->shared.bindings) ||
      resolved.max_nodes > SIZE_MAX / sizeof(*provider->shared.capture_buffers) ||
      resolved.max_nodes > SIZE_MAX / sizeof(*provider->shared.changed_values) ||

      max_values > SIZE_MAX / sizeof(JINJA_CMETA_VALUE)) {
    jinja_cmeta_error_set(error, JINJA_CMETA_ERR_CAPACITY, 0u,
                          "render workspace capacity overflows addressable memory");
    return JINJA_CMETA_ERR_CAPACITY;
  }
  provider->shared.nodes = (JINJA_CMETA_NODE *)jinja_provider_zero(provider, resolved.max_nodes, sizeof(*provider->shared.nodes));
  if (provider->shared.nodes == NULL) {
    jinja_cmeta_error_set(error, provider->shared.status, 0u,
                          "unable to allocate the render node workspace");
    return provider->shared.status;
  }
  provider->shared.changed_values =
      (JINJA_CMETA_VALUE *)jinja_provider_zero(provider, resolved.max_nodes, sizeof(*provider->shared.changed_values));
  if (provider->shared.changed_values == NULL) {
    jinja_cmeta_error_set(error, provider->shared.status, 0u,
                          "unable to allocate the loop call workspace");
    return provider->shared.status;
  }
  provider->shared.semantics.iterator_owner = provider;
  provider->shared.semantics.node_capacity = resolved.max_nodes;
  provider->shared.changed_value_capacity = resolved.max_nodes;
  provider->shared.values.limit = max_values;
  provider->instance = &root_instance;
  provider->context = &provider->instance->root_context;
  provider->autoescape = templ->autoescape;
  provider->shared.semantics.strict_undefined =
      templ->undefined_policy == JINJA_CMETA_UNDEFINED_STRICT;
  provider->shared.semantics.max_string_bytes = resolved.max_string_bytes;
  provider->shared.max_render_depth = resolved.max_render_depth;
  provider->shared.semantics.max_value_visits = resolved.max_value_visits;
  provider->shared.semantics.max_value_depth = resolved.max_value_depth;
  provider->shared.error_offset = &error_offset;
  provider->shared.status = JINJA_CMETA_OK;
  provider->shared.renderer = renderer;
  provider->shared.renderer_data = renderer_data;
  (void)jinja_provider_node(provider, root, root_desc, NULL);

  if (provider->shared.status == JINJA_CMETA_OK) {
    provider->shared.status = jinja_cmeta_cells_init(&provider->shared.cells, templ, max_activations,
        max_cells);
    if (provider->shared.status == JINJA_CMETA_OK) {
      provider->shared.cells.memory = provider->shared.memory;
      provider->shared.status = jinja_scope_initialize(provider, 0u, NULL);
    }
    provider->instance->root_activation = provider->activation;
  }
  if (provider->shared.status == JINJA_CMETA_OK)
    provider->shared.status = jinja_execute_template(provider);
  if (provider->shared.status != JINJA_CMETA_OK && error->status == JINJA_CMETA_OK)
    jinja_cmeta_error_set(error, provider->shared.status, error_offset,
                          provider->shared.status == JINJA_CMETA_ERR_CAPACITY && provider->shared.semantics.value_limit_error != NULL
                              ? provider->shared.semantics.value_limit_error
                          : provider->shared.status == JINJA_CMETA_ERR_CAPACITY
                              ? "render workspace or value limit exceeded"
                          : provider->shared.status == JINJA_CMETA_ERR_METADATA
                              ? "CMeta descriptor or borrowed view is invalid"
                              : "template rendering failed");
  return provider->shared.status;
}

JINJA_CMETA_STATUS jinja_cmeta_render_internal(const JINJA_CMETA_TEMPLATE *templ,
    const cmeta_data_desc *root_desc, const void *root,
    const JINJA_CMETA_RENDER_OPTIONS *options,
    const JINJA_CMETA_RENDERER *renderer, void *renderer_data,
    const JINJA_CMETA_RUNTIME_CONFIG *config, JINJA_CMETA_MEMORY *memory,
    JINJA_CMETA_ERROR *error) {
  JINJA_CMETA_MEMORY local_memory = {.limit = SIZE_MAX};
  int status;
  cmeta_scope(status, cmeta_autos((JINJA_CMETA_PROVIDER, provider)),
      cmeta_body(jinja_render_owned(&provider, templ, root_desc, root, options,
          renderer, renderer_data, config, memory != NULL ? memory : &local_memory, error)));
  return (JINJA_CMETA_STATUS)status;
}

JINJA_CMETA_STATUS jinja_cmeta_render(const JINJA_CMETA_TEMPLATE *templ,
    const cmeta_data_desc *root_desc, const void *root,
    const JINJA_CMETA_RENDER_OPTIONS *options, const JINJA_CMETA_RENDERER *renderer,
    void *renderer_data, JINJA_CMETA_ERROR *error) {
  JINJA_CMETA_STATUS status = jinja_cmeta_render_internal(templ, root_desc, root, options,
      renderer, renderer_data, NULL, NULL, error);
  return status;
}

JINJA_CMETA_STATUS jinja_cmeta_render_ex(const JINJA_CMETA_TEMPLATE *templ,
    const cmeta_data_desc *root_desc, const void *root,
    const JINJA_CMETA_RENDER_OPTIONS *options, const JINJA_CMETA_RUNTIME_CONFIG *config,
    const JINJA_CMETA_RENDERER *renderer, void *renderer_data, JINJA_CMETA_ERROR *error) {
  return jinja_cmeta_render_internal(templ, root_desc, root, options, renderer, renderer_data, config, NULL, error);
}

typedef struct JINJA_STRING_OUTPUT {
  JINJA_CMETA_TEXT bytes;
  size_t limit;
  JINJA_CMETA_STATUS status;
} JINJA_STRING_OUTPUT;

static int jinja_string_output_write(const char *text, size_t size, void *opaque) {
  JINJA_STRING_OUTPUT *output = (JINJA_STRING_OUTPUT *)opaque;
  const size_t used = jinja_cmeta_text_length(&output->bytes);
  if (output->status != JINJA_CMETA_OK) return -1;
  if (!jinja_cmeta_string_append_fits(used, size, output->limit)) {
    output->status = JINJA_CMETA_ERR_CAPACITY;
    return -1;
  }
  output->status = jinja_cmeta_text_append(&output->bytes, text, size);
  return output->status == JINJA_CMETA_OK ? 0 : -1;
}

JINJA_CMETA_STATUS jinja_cmeta_render_string(const JINJA_CMETA_TEMPLATE *templ,
    const cmeta_data_desc *root_desc, const void *root, const JINJA_CMETA_RENDER_OPTIONS *options,
    char **out_text, JINJA_CMETA_ERROR *error) {
  return jinja_cmeta_render_string_ex(templ, root_desc, root, options, NULL, out_text, error);
}

JINJA_CMETA_STATUS jinja_cmeta_render_string_ex(const JINJA_CMETA_TEMPLATE *templ,
    const cmeta_data_desc *root_desc, const void *root, const JINJA_CMETA_RENDER_OPTIONS *options,
    const JINJA_CMETA_RUNTIME_CONFIG *config, char **out_text, JINJA_CMETA_ERROR *error) {
  const JINJA_CMETA_RENDERER renderer = {jinja_string_output_write};
  JINJA_STRING_OUTPUT output = {0};
  JINJA_CMETA_MEMORY memory = {.limit = SIZE_MAX};
  JINJA_CMETA_STATUS status;

  jinja_cmeta_error_clear(error);
  if (templ != NULL) jinja_cmeta_error_name(error, templ->name);
  if (out_text == NULL) {
    jinja_cmeta_error_set(error, JINJA_CMETA_ERR_INVALID_ARGUMENT, 0u, "out_text must not be NULL");
    return JINJA_CMETA_ERR_INVALID_ARGUMENT;
  }
  *out_text = NULL;
  output.limit = jinja_render_options(options).max_string_bytes;
  status = jinja_cmeta_text_init(&output.bytes, &memory);
  if (status != JINJA_CMETA_OK) {
    jinja_cmeta_error_set(error, status, 0u, "unable to initialize the string renderer");
    return status;
  }
  status = jinja_cmeta_render_internal(templ, root_desc, root, options, &renderer, &output, config, &memory, error);
  if (output.status != JINJA_CMETA_OK) {
    status = output.status;
    jinja_cmeta_error_set(error, status, error == NULL ? 0u : error->offset,
        "unable to retain rendered output within byte budget");
  }
  if (status == JINJA_CMETA_OK) {
    const size_t bytes = jinja_cmeta_text_length(&output.bytes) + 1u;
    void *copy = NULL;
    status = jinja_cmeta_memory_status(jinja_cmeta_memory_allocate(&memory, bytes, &copy));
    if (status == JINJA_CMETA_OK) {
      memcpy(copy, jinja_cmeta_text_data(&output.bytes), bytes);
      /* The copy and retained output overlap in the ledger until transfer. */
      jinja_cmeta_memory_disown(&memory, bytes);
      *out_text = (char *)copy;
    } else {
      jinja_cmeta_error_set(error, status, 0u, "unable to copy the rendered output");
    }
  }
  jinja_cmeta_text_destroy(&output.bytes);
  return status;
}
