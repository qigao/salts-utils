#include "jinja_cmeta_expression.h"
#include "jinja_cmeta_builtin.h"
#include "jinja_cmeta_iterator.h"
#include "jinja_cmeta_output.h"
#include "jinja_cmeta_borrow.h"
#include "jinja_cmeta_value_ops.h"
#include "jinja_cmeta_environment.h"

#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static JINJA_CMETA_STATUS jinja_resolve_value_path(JINJA_CMETA_PROVIDER *provider,
                                                   JINJA_CMETA_NODE *context, vstr path,
                                                   JINJA_CMETA_VALUE *value);

static JINJA_CMETA_STATUS jinja_collect_call_input(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, const JINJA_CMETA_EXPRESSION_NODE *expression,
    size_t index, size_t depth, JINJA_CMETA_VALUE *arguments, JINJA_CMETA_CALL_INPUT *input);

static JINJA_CMETA_STATUS jinja_evaluate_recursive_loop(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, const JINJA_CMETA_EXPRESSION_NODE *expression,
    size_t expression_index, size_t depth, JINJA_CMETA_VALUE *value, JINJA_CMETA_VALUE *arguments);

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

JINJA_CMETA_STATUS jinja_global_value(JINJA_CMETA_PROVIDER *provider,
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

JINJA_CMETA_STATUS jinja_host_call_value(JINJA_CMETA_PROVIDER *provider,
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
    const size_t offset = provider->shared.output.slice_byte_count;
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
            : vstr_from_buf(provider->shared.output.slice_bytes + offset, result.value.string.len)};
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

JINJA_CMETA_STATUS jinja_expression_value(JINJA_CMETA_PROVIDER *provider,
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


JINJA_CMETA_STATUS jinja_program_value(JINJA_CMETA_PROVIDER *provider,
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
