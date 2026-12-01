#include "jinja_cmeta_scope.h"
#include "jinja_cmeta_expression.h"
#include "jinja_cmeta_iterator.h"
#include "jinja_cmeta_value_ops.h"

#include <string.h>

typedef struct JINJA_CMETA_BINDING {
  vstr name;
  JINJA_CMETA_VALUE value;
  const JINJA_CMETA_INSTRUCTION *attribute;
} JINJA_CMETA_BINDING;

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

const JINJA_CMETA_VALUE *jinja_binding_find(JINJA_CMETA_PROVIDER *provider, vstr name) {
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

JINJA_CMETA_STATUS jinja_binding_write(JINJA_CMETA_PROVIDER *provider, vstr name,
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

JINJA_CMETA_STATUS jinja_scope_enter(JINJA_CMETA_PROVIDER *provider) {
  if (provider->scope_depth == JINJA_CMETA_MAX_BLOCK_DEPTH) return JINJA_CMETA_ERR_CAPACITY;
  provider->scopes[provider->scope_depth] =
      (JINJA_CMETA_SCOPE){.first_binding = provider->binding_count,
          .lexical_scope = provider->lexical_scope, .clear_scope = SIZE_MAX, .activation = provider->activation,
          .instance = provider->instance, .template_context = provider->context};
  ++provider->scope_depth;
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_scope_leave(JINJA_CMETA_PROVIDER *provider) {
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

JINJA_CMETA_STATUS jinja_scope_load(JINJA_CMETA_PROVIDER *provider,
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

JINJA_CMETA_STATUS jinja_scope_initialize(JINJA_CMETA_PROVIDER *provider,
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

size_t jinja_scope_index(const JINJA_CMETA_PROVIDER *provider,
    size_t pc, JINJA_CMETA_SCOPE_PART part) {
  size_t offset = provider->instance->templ->instructions[pc].source_offset;
  for (size_t i = 1u; i < provider->instance->templ->lexical_scope_count; ++i) {
    const JINJA_CMETA_LEXICAL_SCOPE *scope = &provider->instance->templ->lexical_scopes[i];
    if (scope->source_offset == offset && scope->part == part)
      return i;
  }
  return SIZE_MAX;
}

JINJA_CMETA_STATUS jinja_scope_at(JINJA_CMETA_PROVIDER *provider,
    size_t pc, JINJA_CMETA_SCOPE_PART part, JINJA_CMETA_ACTIVATION *parent) {
  if (provider->instance->templ->lexical_scope_count == 0u) return JINJA_CMETA_ERR_METADATA;
  return jinja_scope_initialize(provider, jinja_scope_index(provider, pc, part), parent);
}

JINJA_CMETA_STATUS jinja_loop_bind(JINJA_CMETA_PROVIDER *provider, JINJA_CMETA_NODE *node) {
  if (provider->activation == NULL) return JINJA_CMETA_ERR_METADATA;
  const JINJA_CMETA_CELL_BINDING *binding = jinja_lexical_binding(provider, vstr_from_cstr("loop"), 1);
  if (binding == NULL || binding->load != JINJA_CMETA_CELL_ARGUMENT) return JINJA_CMETA_OK;
  JINJA_CMETA_VALUE value = {.kind = JINJA_CMETA_VALUE_LOOP, .loop = node->loop_sequence};
  return jinja_binding_write(provider, vstr_from_cstr("loop"), &value);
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

JINJA_CMETA_STATUS jinja_namespace_guard(JINJA_CMETA_PROVIDER *provider, size_t pc) {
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
                                                  size_t *pc, JINJA_CMETA_VALUE *value,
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
    status = jinja_collect_assignment(provider, pc, &item,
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

JINJA_CMETA_STATUS jinja_unpack_assignment(JINJA_CMETA_PROVIDER *provider,
    size_t *pc, JINJA_CMETA_VALUE *value) {
  JINJA_CMETA_BINDING pending[JINJA_CMETA_MAX_COMPILED_EXPRESSIONS];
  size_t count = 0u;
  JINJA_CMETA_STATUS status = jinja_collect_assignment(provider, pc, value, pending, &count, 0u);
  return status == JINJA_CMETA_OK ? jinja_publish_assignments(provider, pending, count) : status;
}

/* Rebuild the yielded target shape from its final bindings. This preserves
 * repeated names and avoids consuming an unpacked iterator again in the body.
 * O(target nodes * active bindings), bounded by the compiled target tree. */
JINJA_CMETA_STATUS jinja_assignment_result(JINJA_CMETA_PROVIDER *provider,
    size_t *pc, size_t depth, JINJA_CMETA_VALUE *value) {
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
    status = jinja_assignment_result(provider, pc, depth + 1u,
        jinja_cmeta_values_at(&provider->shared.values, offset + i));
    if (status != JINJA_CMETA_OK) return status;
  }
  *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_TUPLE,
      .collection_item_count = count,
      .collection_values = count ? jinja_cmeta_values_at(&provider->shared.values, offset) : NULL};
  return *pc == target->end ? JINJA_CMETA_OK : JINJA_CMETA_ERR_RENDER;
}

JINJA_CMETA_STATUS jinja_with_begin(JINJA_CMETA_PROVIDER *provider,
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
      status = jinja_collect_assignment(provider, &next, &value, pending, &count, 0u);
    if (status != JINJA_CMETA_OK) return status;
  }
  if (next != end) return JINJA_CMETA_ERR_RENDER;
  status = jinja_scope_enter(provider);
  if (status == JINJA_CMETA_OK) status = jinja_scope_at(provider, *pc, JINJA_CMETA_SCOPE_BODY, NULL);
  if (status == JINJA_CMETA_OK) status = jinja_publish_assignments(provider, pending, count);
  if (status == JINJA_CMETA_OK) *pc = end;
  return status;
}

JINJA_CMETA_STATUS jinja_module_export(JINJA_CMETA_TEMPLATE_INSTANCE *instance,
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
JINJA_CMETA_STATUS jinja_context_derive(JINJA_CMETA_PROVIDER *provider,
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

JINJA_CMETA_STATUS jinja_macro_parameters(JINJA_CMETA_PROVIDER *provider,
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
