#include "jinja_cmeta_builtin.h"
#include "jinja_cmeta_iterator.h"
#include "jinja_cmeta_borrow.h"
#include "jinja_cmeta_scalar.h"
#include "jinja_cmeta_value_ops.h"
#include "jinja_cmeta_environment.h"
#include "jinja_float.h"
#include "parser/jinja_text_lexer.h"

#include <cmeta/object_scope.h>
#include <time.h>
#include <errno.h>
#include <float.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define JINJA_CMETA_DECIMAL_RADIX 10u
const char jinja_groupby_identity = 0;

typedef struct JINJA_CMETA_STRING_OUTPUT {
  JINJA_CMETA_PROVIDER *provider;
  JINJA_CMETA_TEXT bytes;
} JINJA_CMETA_STRING_OUTPUT;

static JINJA_CMETA_STATUS jinja_value_test(JINJA_CMETA_PROVIDER *provider,
                                           const JINJA_CMETA_VALUE *value,
                                           JINJA_CMETA_TEST_KIND test, int *result) {
  const cmeta_data_desc *desc = NULL;
  cmeta_data_kind kind = CMETA_DATA_CUSTOM;

  if (value == NULL || result == NULL || test < JINJA_CMETA_TEST_DEFINED ||
      test > JINJA_CMETA_TEST_EVEN)
    return JINJA_CMETA_ERR_RENDER;
  if (value->kind == JINJA_CMETA_VALUE_BORROWED) {
    desc = value->borrowed.desc;
    if (value->borrowed.object == NULL || !cmeta_data_desc_valid(desc)) return JINJA_CMETA_ERR_METADATA;
    kind = desc->kind;
  }

  switch (test) {
  case JINJA_CMETA_TEST_FILTER:
  case JINJA_CMETA_TEST_TEST: {
    int hashable;
    JINJA_CMETA_STATUS status = jinja_dict_key_hashable(&provider->shared.semantics, value, &hashable);
    if (status != JINJA_CMETA_OK) return status;
    if (!hashable) return JINJA_CMETA_ERR_RENDER;
    *result = 0;
    if (!jinja_value_is_string(value)) return JINJA_CMETA_OK;
    JINJA_CMETA_SCALAR scalar;
    status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, value, &scalar);
    if (status != JINJA_CMETA_OK) return status;
    if (scalar.size > provider->shared.semantics.max_string_bytes) return JINJA_CMETA_ERR_CAPACITY;
    vstr name = vstr_from_buf((const char *)scalar.data, scalar.size);
    if (vstr_utf8_invalid_offset(name) != SIZE_MAX) return JINJA_CMETA_ERR_METADATA;
    JINJA_CMETA_EXPRESSION_KIND filter_kind;
    JINJA_CMETA_TEST_KIND test_kind;
    *result = test == JINJA_CMETA_TEST_FILTER ? jinja_builtin_filter_kind(name, &filter_kind)
                                             : jinja_builtin_test_kind(name, &test_kind);
    if (!*result) {
      *result = test == JINJA_CMETA_TEST_FILTER
          ? jinja_cmeta_env_find_filter(provider->instance->templ->env, name) != NULL
          : jinja_cmeta_env_find_test(provider->instance->templ->env, name) != NULL;
    }
    return JINJA_CMETA_OK;
  }
  case JINJA_CMETA_TEST_DIVISIBLEBY:
  case JINJA_CMETA_TEST_SAMEAS:
  case JINJA_CMETA_TEST_IN:
  case JINJA_CMETA_TEST_EQUAL:
  case JINJA_CMETA_TEST_NOT_EQUAL:
  case JINJA_CMETA_TEST_LESS:
  case JINJA_CMETA_TEST_LESS_EQUAL:
  case JINJA_CMETA_TEST_GREATER:
  case JINJA_CMETA_TEST_GREATER_EQUAL:
    return JINJA_CMETA_ERR_RENDER;
  case JINJA_CMETA_TEST_ODD:
  case JINJA_CMETA_TEST_EVEN: {
    enum { PARITY_DIVISOR = 2 };
    JINJA_CMETA_SCALAR scalar;
    JINJA_CMETA_STATUS status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, value, &scalar);
    int odd;
    if (status != JINJA_CMETA_OK) return status;
    switch (scalar.kind) {
    case JINJA_CMETA_SCALAR_BOOL: odd = scalar.boolean; break;
    case JINJA_CMETA_SCALAR_SINT: odd = scalar.sint % PARITY_DIVISOR != 0; break;
    case JINJA_CMETA_SCALAR_UINT: odd = scalar.uint % PARITY_DIVISOR != 0u; break;
    case JINJA_CMETA_SCALAR_FLOAT: {
      double remainder = isfinite(scalar.floating) ? fabs(fmod(scalar.floating, PARITY_DIVISOR)) : NAN;
      *result = remainder == (test == JINJA_CMETA_TEST_ODD ? 1.0 : 0.0);
      return JINJA_CMETA_OK;
    }
    default: return JINJA_CMETA_ERR_RENDER;
    }
    *result = test == JINJA_CMETA_TEST_ODD ? odd : !odd;
    return JINJA_CMETA_OK;
  }
  case JINJA_CMETA_TEST_ESCAPED:
    *result = jinja_value_is_safe(value);
    return JINJA_CMETA_OK;
  case JINJA_CMETA_TEST_DEFINED:
    *result = value->kind != JINJA_CMETA_VALUE_UNDEFINED;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_TEST_UNDEFINED:
    *result = value->kind == JINJA_CMETA_VALUE_UNDEFINED;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_TEST_NONE:
    *result = value->kind == JINJA_CMETA_VALUE_NONE;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_TEST_BOOLEAN:
    *result = value->kind == JINJA_CMETA_VALUE_BOOL ||
              (value->kind == JINJA_CMETA_VALUE_BORROWED && kind == CMETA_DATA_BOOL);
    return JINJA_CMETA_OK;
  case JINJA_CMETA_TEST_TRUE:
  case JINJA_CMETA_TEST_FALSE: {
    bool boolean = false;
    int is_boolean = 0;
    if (value->kind == JINJA_CMETA_VALUE_BOOL) {
      boolean = value->boolean;
      is_boolean = 1;
    } else if (value->kind == JINJA_CMETA_VALUE_BORROWED && kind == CMETA_DATA_BOOL) {
      memcpy(&boolean, value->borrowed.object, sizeof(boolean));
      is_boolean = 1;
    }
    *result = is_boolean && (test == JINJA_CMETA_TEST_TRUE ? boolean != false : boolean == false);
    return JINJA_CMETA_OK;
  }
  case JINJA_CMETA_TEST_INTEGER:
    *result = value->kind == JINJA_CMETA_VALUE_INTEGER ||
              (value->kind == JINJA_CMETA_VALUE_BORROWED &&
               (kind == CMETA_DATA_SINT || kind == CMETA_DATA_UINT));
    return JINJA_CMETA_OK;
  case JINJA_CMETA_TEST_FLOAT:
    *result = value->kind == JINJA_CMETA_VALUE_FLOAT ||
              (value->kind == JINJA_CMETA_VALUE_BORROWED && kind == CMETA_DATA_FLOAT);
    return JINJA_CMETA_OK;
  case JINJA_CMETA_TEST_NUMBER:
    *result = value->kind == JINJA_CMETA_VALUE_BOOL || value->kind == JINJA_CMETA_VALUE_INTEGER ||
              value->kind == JINJA_CMETA_VALUE_FLOAT ||
              (value->kind == JINJA_CMETA_VALUE_BORROWED &&
               (kind == CMETA_DATA_BOOL || kind == CMETA_DATA_SINT || kind == CMETA_DATA_UINT ||
                kind == CMETA_DATA_FLOAT));
    return JINJA_CMETA_OK;
  case JINJA_CMETA_TEST_STRING:
    *result = value->kind == JINJA_CMETA_VALUE_STRING ||
              (value->kind == JINJA_CMETA_VALUE_BORROWED && kind == CMETA_DATA_STRING);
    return JINJA_CMETA_OK;
  case JINJA_CMETA_TEST_MAPPING:
    *result = value->kind == JINJA_CMETA_VALUE_DICT ||
              (value->kind == JINJA_CMETA_VALUE_BORROWED &&
               (kind == CMETA_DATA_STRUCT || kind == CMETA_DATA_MAP));
    return JINJA_CMETA_OK;
  case JINJA_CMETA_TEST_SEQUENCE:
    *result =
        value->kind == JINJA_CMETA_VALUE_RANGE || value->kind == JINJA_CMETA_VALUE_UNDEFINED ||
        value->kind == JINJA_CMETA_VALUE_STRING || jinja_value_is_container(value->kind) ||
        (value->kind == JINJA_CMETA_VALUE_BORROWED &&
         (kind == CMETA_DATA_STRING || kind == CMETA_DATA_BYTES || kind == CMETA_DATA_STRUCT ||
          kind == CMETA_DATA_SEQUENCE || kind == CMETA_DATA_MAP || jinja_is_sequence_desc(desc)));
    return JINJA_CMETA_OK;
  case JINJA_CMETA_TEST_ITERABLE:
    *result = value->kind == JINJA_CMETA_VALUE_LOOP ||
              value->kind == JINJA_CMETA_VALUE_ITERATOR || value->kind == JINJA_CMETA_VALUE_RANGE ||
              value->kind == JINJA_CMETA_VALUE_UNDEFINED ||
              value->kind == JINJA_CMETA_VALUE_STRING || jinja_value_is_container(value->kind) ||
              (value->kind == JINJA_CMETA_VALUE_BORROWED &&
               (kind == CMETA_DATA_STRING || kind == CMETA_DATA_BYTES ||
                kind == CMETA_DATA_STRUCT || kind == CMETA_DATA_SEQUENCE ||
                kind == CMETA_DATA_SET || kind == CMETA_DATA_MAP || jinja_is_sequence_desc(desc)));
    return JINJA_CMETA_OK;
  case JINJA_CMETA_TEST_CALLABLE:
    *result = value->kind == JINJA_CMETA_VALUE_LOOP || value->kind == JINJA_CMETA_VALUE_JOINER ||
              value->kind == JINJA_CMETA_VALUE_CALLABLE || value->kind == JINJA_CMETA_VALUE_UNDEFINED;
    return JINJA_CMETA_OK;
  }
  return JINJA_CMETA_ERR_RENDER;
}






JINJA_CMETA_STATUS jinja_repeat_collection(JINJA_CMETA_PROVIDER *provider,
                                                  const JINJA_CMETA_VALUE *sequence,
                                                  const JINJA_CMETA_VALUE *multiplier,
                                                  JINJA_CMETA_VALUE *result) {
  int64_t repetitions;
  int valid;
  size_t count = 0u;
  size_t offset = provider->shared.collection_value_count;
  size_t i;
  JINJA_CMETA_STATUS status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, multiplier, &repetitions, &valid);
  if (status != JINJA_CMETA_OK) return status;
  if (!valid) return JINJA_CMETA_ERR_RENDER;
  if (offset > jinja_value_slot_limit(provider)) return JINJA_CMETA_ERR_CAPACITY;
  if (sequence->kind == JINJA_CMETA_VALUE_TUPLE && repetitions == 1) {
    *result = *sequence;
    return JINJA_CMETA_OK;
  }
  if (repetitions > 0 && sequence->collection_item_count != 0u) {
    if ((uint64_t)repetitions >
        (jinja_value_slot_limit(provider) - offset) / sequence->collection_item_count)
      return JINJA_CMETA_ERR_CAPACITY;
    count = (size_t)repetitions * sequence->collection_item_count;
    if (sequence->collection_values == NULL) return JINJA_CMETA_ERR_RENDER;
    JINJA_CMETA_STATUS storage_status = jinja_ensure_collection_storage(provider, count);
    if (storage_status != JINJA_CMETA_OK) return storage_status;
    /* O(result length), bounded by the checked workspace remainder. */
    for (i = 0u; i < count; i += sequence->collection_item_count)
      memcpy(jinja_cmeta_values_at(&provider->shared.values, offset + i), sequence->collection_values,
             sequence->collection_item_count * sizeof(JINJA_CMETA_VALUE));
  }
  provider->shared.collection_value_count += count;
  *result = (JINJA_CMETA_VALUE){.kind = sequence->kind,
                                .collection_item_count = count,
                                .collection_values =
                                    count != 0u ? jinja_cmeta_values_at(&provider->shared.values, offset) : NULL};
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_add_collections(JINJA_CMETA_PROVIDER *provider,
                                                const JINJA_CMETA_VALUE *left,
                                                const JINJA_CMETA_VALUE *right,
                                                JINJA_CMETA_VALUE *result) {
  size_t count;
  size_t offset = provider->shared.collection_value_count;
  if (left->kind != right->kind) return JINJA_CMETA_ERR_RENDER;
  if (left->kind == JINJA_CMETA_VALUE_TUPLE &&
      (left->collection_item_count == 0u || right->collection_item_count == 0u)) {
    *result = left->collection_item_count == 0u ? *right : *left;
    return JINJA_CMETA_OK;
  }
  if (right->collection_item_count > SIZE_MAX - left->collection_item_count)
    return JINJA_CMETA_ERR_CAPACITY;
  count = left->collection_item_count + right->collection_item_count;
  if (offset > jinja_value_slot_limit(provider) ||
      count > jinja_value_slot_limit(provider) - offset)
    return JINJA_CMETA_ERR_CAPACITY;
  if (count != 0u && (
                      (left->collection_item_count != 0u && left->collection_values == NULL) ||
                      (right->collection_item_count != 0u && right->collection_values == NULL)))
    return JINJA_CMETA_ERR_RENDER;
  JINJA_CMETA_STATUS storage_status = jinja_ensure_collection_storage(provider, count);
  if (storage_status != JINJA_CMETA_OK) return storage_status;
  /* Operands are immutable snapshots preceding the newly reserved result region. */
  if (left->collection_item_count != 0u)
    memcpy(jinja_cmeta_values_at(&provider->shared.values, offset), left->collection_values,
           left->collection_item_count * sizeof(JINJA_CMETA_VALUE));
  if (right->collection_item_count != 0u)
    memcpy(jinja_cmeta_values_at(&provider->shared.values, offset + left->collection_item_count),
           right->collection_values,
           right->collection_item_count * sizeof(JINJA_CMETA_VALUE));
  provider->shared.collection_value_count += count;
  *result = (JINJA_CMETA_VALUE){.kind = left->kind,
                                .collection_item_count = count,
                                .collection_values =
                                    count != 0u ? jinja_cmeta_values_at(&provider->shared.values, offset) : NULL};
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_absolute_value(JINJA_CMETA_PROVIDER *provider,
                                               const JINJA_CMETA_VALUE *operand,
                                               JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_NUMBER number;
  JINJA_CMETA_STATUS status = jinja_number_from_value(provider->shared.semantics.max_string_bytes, operand, &number);
  if (status != JINJA_CMETA_OK) return status;
  if (number.kind == JINJA_CMETA_NUMBER_FLOAT)
    *result =
        (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_FLOAT, .floating = fabs(number.floating)};
  else {
    if (number.integer == INT64_MIN) return JINJA_CMETA_ERR_CAPACITY;
    const int integer_object = operand->kind == JINJA_CMETA_VALUE_INTEGER ||
        (operand->kind == JINJA_CMETA_VALUE_BORROWED && operand->borrowed.desc != NULL &&
         (operand->borrowed.desc->kind == CMETA_DATA_SINT || operand->borrowed.desc->kind == CMETA_DATA_UINT));
    if (integer_object && number.integer >= 0) {
      *result = *operand;
      return JINJA_CMETA_OK;
    }
    *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_INTEGER,
                                  .integer = number.integer < 0 ? -number.integer : number.integer};
  }
  return JINJA_CMETA_OK;
}


static JINJA_CMETA_STATUS jinja_string_value(JINJA_CMETA_PROVIDER *provider,
                                            JINJA_CMETA_VALUE *operand,
                                            JINJA_CMETA_VALUE *value) {
  if (provider->shared.semantics.strict_undefined && operand != NULL &&
      operand->kind == JINJA_CMETA_VALUE_UNDEFINED)
    return JINJA_CMETA_ERR_RENDER;
  if (jinja_value_is_string(operand)) {
    JINJA_CMETA_SCALAR scalar;
    JINJA_CMETA_STATUS status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, operand, &scalar);
    if (status == JINJA_CMETA_OK)
      *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
          .identity = operand->identity,
          .string_safe = jinja_value_is_safe(operand),
          .string = vstr_from_buf((const char *)scalar.data, scalar.size)};
    return status;
  }
  JINJA_CMETA_VALUE empty = {.kind = JINJA_CMETA_VALUE_STRING, .string = vstr_from_cstr("")};
  return jinja_concat_values(provider, operand, &empty, value);
}

static JINJA_CMETA_STATUS jinja_urlencode_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, JINJA_CMETA_VALUE *result);
static JINJA_CMETA_STATUS jinja_xmlattr_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, const JINJA_CMETA_VALUE *autospace, JINJA_CMETA_VALUE *result);
static JINJA_CMETA_STATUS jinja_wordwrap_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, const JINJA_CMETA_VALUE *const parameters[], JINJA_CMETA_VALUE *result);

static JINJA_CMETA_STATUS jinja_wordcount_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_VALUE string;
  JINJA_CMETA_STATUS status = jinja_string_value(provider, operand, &string);
  if (status != JINJA_CMETA_OK) return status;
  if (string.string.len > provider->shared.semantics.max_string_bytes) return JINJA_CMETA_ERR_CAPACITY;
  size_t count;
  if (!jinja_text_wordcount(string.string, &count)) return JINJA_CMETA_ERR_METADATA;
  if (count > (size_t)INT64_MAX) return JINJA_CMETA_ERR_CAPACITY;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_INTEGER, .integer = (int64_t)count};
  return JINJA_CMETA_OK;
}


JINJA_CMETA_STATUS jinja_safety_value(JINJA_CMETA_PROVIDER *provider,
                                             JINJA_CMETA_VALUE *operand,
                                             JINJA_CMETA_EXPRESSION_KIND kind,
                                             JINJA_CMETA_VALUE *value) {
  JINJA_CMETA_STATUS status = jinja_string_value(provider, operand, value);
  size_t start = provider->shared.slice_byte_count;
  if (status != JINJA_CMETA_OK) return status;
  if (kind != JINJA_CMETA_EXPRESSION_ESCAPE || !value->string_safe)
    value->identity = (JINJA_CMETA_IDENTITY){0};
  if (kind != JINJA_CMETA_EXPRESSION_SAFE &&
      (kind == JINJA_CMETA_EXPRESSION_FORCEESCAPE || !value->string_safe) && value->string.len != 0u) {
    if (jinja_html_write(value->string.data, value->string.len, jinja_concat_write, provider) != 0)
      return provider->shared.status;
    value->string = vstr_from_buf(provider->shared.slice_bytes + start, provider->shared.slice_byte_count - start);
  }
  value->string_safe = 1;
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_markup_concat(JINJA_CMETA_PROVIDER *provider,
                                               JINJA_CMETA_VALUE *left,
                                               JINJA_CMETA_VALUE *right,
                                               JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_VALUE escaped_left, escaped_right;
  JINJA_CMETA_STATUS status;
  if (!jinja_value_is_safe(left) && !jinja_value_is_safe(right))
    return jinja_concat_values(provider, left, right, result);
  status = jinja_safety_value(provider, left, JINJA_CMETA_EXPRESSION_ESCAPE, &escaped_left);
  if (status == JINJA_CMETA_OK)
    status = jinja_safety_value(provider, right, JINJA_CMETA_EXPRESSION_ESCAPE, &escaped_right);
  if (status == JINJA_CMETA_OK)
    status = jinja_concat_values(provider, &escaped_left, &escaped_right, result);
  if (status == JINJA_CMETA_OK) result->string_safe = 1;
  return status;
}

static JINJA_CMETA_STATUS jinja_center_padding(JINJA_CMETA_PROVIDER *provider, size_t count) {
  static const char spaces[] = "                                ";
  while (count != 0u) {
    size_t chunk = count < sizeof(spaces) - 1u ? count : sizeof(spaces) - 1u;
    if (jinja_concat_write(spaces, chunk, provider) != 0) return provider->shared.status;
    count -= chunk;
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_center_value(JINJA_CMETA_PROVIDER *provider,
                                            JINJA_CMETA_VALUE *operand,
                                            const JINJA_CMETA_VALUE *width_value,
                                            JINJA_CMETA_VALUE *value) {
  enum { CENTER_DEFAULT_WIDTH = 80 };
  JINJA_CMETA_VALUE string, length;
  int64_t width = CENTER_DEFAULT_WIDTH;
  int valid;
  size_t padding, left, offset;
  JINJA_CMETA_STATUS status = jinja_string_value(provider, operand, &string);
  if (status != JINJA_CMETA_OK) return status;
  if (width_value != NULL) {
    status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, width_value, &width, &valid);
    if (status != JINJA_CMETA_OK) return status;
    if (!valid) return JINJA_CMETA_ERR_RENDER;
  }
  status = jinja_value_length(provider, &string, &length);
  if (status != JINJA_CMETA_OK) return status;
  if (width <= length.integer) {
    *value = string;
    if (value->string_safe) value->identity = (JINJA_CMETA_IDENTITY){0};
    return JINJA_CMETA_OK;
  }
  if ((uint64_t)(width - length.integer) > SIZE_MAX) return JINJA_CMETA_ERR_CAPACITY;
  padding = (size_t)(width - length.integer);
  offset = provider->shared.slice_byte_count;
  if (offset > provider->shared.semantics.max_string_bytes ||
      string.string.len > provider->shared.semantics.max_string_bytes - offset ||
      padding > provider->shared.semantics.max_string_bytes - offset - string.string.len)
    return JINJA_CMETA_ERR_CAPACITY;
  /* Match Python's odd-margin placement; width counts scalars, storage counts bytes.
     O(input bytes + padding) time, output retained in the render-owned byte workspace. */
  left = padding / 2u + (padding & (size_t)width & 1u);
  status = jinja_center_padding(provider, left);
  if (status == JINJA_CMETA_OK &&
      jinja_concat_write(string.string.data, string.string.len, provider) != 0)
    status = provider->shared.status;
  if (status == JINJA_CMETA_OK) status = jinja_center_padding(provider, padding - left);
  if (status != JINJA_CMETA_OK) return status;
  *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
      .string_safe = string.string_safe,
      .string = vstr_from_buf(provider->shared.slice_bytes + offset, string.string.len + padding)};
  return JINJA_CMETA_OK;
}

/* Jinja splitlines normalizes these separators, but not tab or U+001F. */
static int jinja_text_linebreak(uint32_t scalar) {
  enum { NEXT_LINE = 0x85, LINE_SEPARATOR = 0x2028, PARAGRAPH_SEPARATOR = 0x2029,
         FILE_SEPARATOR = 0x1c, GROUP_SEPARATOR = 0x1d, RECORD_SEPARATOR = 0x1e };
  return scalar == '\n' || scalar == '\r' || scalar == '\v' || scalar == '\f' ||
      scalar == NEXT_LINE || scalar == LINE_SEPARATOR || scalar == PARAGRAPH_SEPARATOR ||
      scalar == FILE_SEPARATOR || scalar == GROUP_SEPARATOR || scalar == RECORD_SEPARATOR;
}

static JINJA_CMETA_STATUS jinja_indent_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, const JINJA_CMETA_VALUE *const parameters[],
    JINJA_CMETA_VALUE *result) {
  enum { WIDTH, FIRST, BLANK, DEFAULT_WIDTH = 4 };
  JINJA_CMETA_VALUE string, prefix = {.kind = JINJA_CMETA_VALUE_STRING, .string = {"", 0u}};
  int64_t width = DEFAULT_WIDTH;
  int first = 0, blank = 0, valid, string_width = 0;
  JINJA_CMETA_STATUS status;
  if (!jinja_value_is_string(operand)) return JINJA_CMETA_ERR_RENDER;
  status = jinja_string_value(provider, operand, &string);
  if (status != JINJA_CMETA_OK) return status;
  if (parameters[WIDTH] != NULL) {
    string_width = jinja_value_is_string(parameters[WIDTH]);
    if (string_width) {
      JINJA_CMETA_VALUE argument = *parameters[WIDTH];
      status = jinja_string_value(provider, &argument, &prefix);
    } else {
      status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, parameters[WIDTH], &width, &valid);
      if (status == JINJA_CMETA_OK && !valid) status = JINJA_CMETA_ERR_RENDER;
      if (width < 0) width = 0;
      if ((uint64_t)width > SIZE_MAX) return JINJA_CMETA_ERR_CAPACITY;
    }
    if (status != JINJA_CMETA_OK) return status;
  }
  if (parameters[FIRST] != NULL) status = jinja_value_truthy(provider, parameters[FIRST], &first);
  if (status == JINJA_CMETA_OK && parameters[BLANK] != NULL)
    status = jinja_value_truthy(provider, parameters[BLANK], &blank);
  if (status != JINJA_CMETA_OK) return status;
  prefix.string_safe |= string.string_safe;
  size_t start = provider->shared.slice_byte_count, cursor = 0u;
  /* O(input + output bytes). The virtual final LF reproduces Jinja's trailing
   * empty line, including its merge with a trailing CR, without copying input. */
  for (size_t line_index = 0u;; ++line_index) {
    size_t begin = cursor, end = cursor;
    int last = 1;
    while (cursor < string.string.len) {
      unicode_scalar scalar;
      if (unicode_utf8_next(string.string, &cursor, &scalar) != SALTS_UNICODE_OK)
        return JINJA_CMETA_ERR_METADATA;
      if (jinja_text_linebreak(scalar.value)) {
        end = scalar.byte_offset;
        last = scalar.value == '\r' && cursor == string.string.len;
        if (scalar.value == '\r' && cursor < string.string.len && string.string.data[cursor] == '\n')
          ++cursor;
        break;
      }
      end = cursor;
    }
    if (line_index != 0u) {
      if (jinja_concat_write("\n", 1u, provider) != 0) return provider->shared.status;
      if (blank || end != begin) {
        status = string_width
            ? (jinja_concat_write(prefix.string.data, prefix.string.len, provider) == 0
                ? JINJA_CMETA_OK : provider->shared.status)
            : jinja_center_padding(provider, (size_t)width);
        if (status != JINJA_CMETA_OK) return status;
      }
    }
    vstr line = end == begin ? vstr_from_cstr("")
        : vstr_from_buf(string.string.data + begin, end - begin);
    int escape = !string.string_safe && prefix.string_safe && (blank || line_index != 0u);
    if ((escape ? jinja_html_write(line.data, line.len, jinja_concat_write, provider)
                : jinja_concat_write(line.data, line.len, provider)) != 0)
      return provider->shared.status;
    if (last) break;
  }
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
      .string_safe = string.string_safe || (blank && prefix.string_safe),
      .string = provider->shared.slice_byte_count == start ? vstr_from_cstr("")
          : vstr_from_buf(provider->shared.slice_bytes + start, provider->shared.slice_byte_count - start)};
  if (!first) return JINJA_CMETA_OK;
  if (!string_width) {
    size_t padding = provider->shared.slice_byte_count;
    status = jinja_center_padding(provider, (size_t)width);
    if (status != JINJA_CMETA_OK) return status;
    prefix.string = width == 0 ? vstr_from_cstr("")
        : vstr_from_buf(provider->shared.slice_bytes + padding, (size_t)width);
  }
  /* A Markup prefix promotes and escapes the complete first=True result. */
  JINJA_CMETA_VALUE body = *result;
  return jinja_markup_concat(provider, &prefix, &body, result);
}

static JINJA_CMETA_STATUS jinja_truncate_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, const JINJA_CMETA_VALUE *const parameters[],
    JINJA_CMETA_VALUE *result) {
  enum { LENGTH, KILLWORDS, END, LEEWAY, DEFAULT_LENGTH = 255, DEFAULT_LEEWAY = 5 };
  JINJA_CMETA_NUMBER length = {.kind = JINJA_CMETA_NUMBER_INTEGER, .integer = DEFAULT_LENGTH};
  JINJA_CMETA_NUMBER leeway = {.kind = JINJA_CMETA_NUMBER_INTEGER, .integer = DEFAULT_LEEWAY};
  JINJA_CMETA_VALUE suffix = {.kind = JINJA_CMETA_VALUE_STRING, .string = {"...", sizeof("...") - 1u}};
  JINJA_CMETA_VALUE input_length, suffix_length, prefix;
  JINJA_CMETA_STATUS status = JINJA_CMETA_OK;
  if (parameters[LENGTH] != NULL) status = jinja_number_from_value(provider->shared.semantics.max_string_bytes, parameters[LENGTH], &length);
  if (status == JINJA_CMETA_OK && parameters[LEEWAY] != NULL && parameters[LEEWAY]->kind != JINJA_CMETA_VALUE_NONE)
    status = jinja_number_from_value(provider->shared.semantics.max_string_bytes, parameters[LEEWAY], &leeway);
  if (status != JINJA_CMETA_OK) return status;
  if (parameters[END] != NULL) suffix = *parameters[END];
  status = jinja_value_length(provider, &suffix, &suffix_length);
  if (status != JINJA_CMETA_OK) return status;
  if ((length.kind == JINJA_CMETA_NUMBER_INTEGER ? length.integer < suffix_length.integer
          : !(length.floating >= (double)suffix_length.integer)) ||
      (leeway.kind == JINJA_CMETA_NUMBER_INTEGER ? leeway.integer < 0 : !(leeway.floating >= 0.0)))
    return JINJA_CMETA_ERR_RENDER;
  status = jinja_value_length(provider, operand, &input_length);
  if (status != JINJA_CMETA_OK) return status;
  int unchanged = length.kind == JINJA_CMETA_NUMBER_INTEGER && leeway.kind == JINJA_CMETA_NUMBER_INTEGER
      ? (uint64_t)input_length.integer <= (uint64_t)length.integer + (uint64_t)leeway.integer
      : (double)input_length.integer <=
          (length.kind == JINJA_CMETA_NUMBER_INTEGER ? (double)length.integer : length.floating) +
          (leeway.kind == JINJA_CMETA_NUMBER_INTEGER ? (double)leeway.integer : leeway.floating);
  if (unchanged) { *result = *operand; return JINJA_CMETA_OK; }
  if (length.kind != JINJA_CMETA_NUMBER_INTEGER ||
      !jinja_value_is_string(operand) || !jinja_value_is_string(&suffix)) return JINJA_CMETA_ERR_RENDER;
  int killwords = 0;
  if (parameters[KILLWORDS] != NULL) {
    status = jinja_value_truthy(provider, parameters[KILLWORDS], &killwords);
    if (status != JINJA_CMETA_OK) return status;
  }
  status = jinja_string_value(provider, operand, &prefix);
  if (status != JINJA_CMETA_OK) return status;
  /* Lengths count Unicode scalars; word truncation splits only on ASCII space. */
  prefix.string = vstr_utf8_sub(prefix.string, 0u, (size_t)(length.integer - suffix_length.integer));
  prefix.identity = (JINJA_CMETA_IDENTITY){0};
  if (!killwords) {
    vstr before, match, after;
    if (vstr_rpartition(prefix.string, vstr_from_cstr(" "), &before, &match, &after)) prefix.string = before;
  }
  return jinja_markup_concat(provider, &prefix, &suffix, result);
}

static JINJA_CMETA_STATUS jinja_trim_value(JINJA_CMETA_PROVIDER *provider,
                                          JINJA_CMETA_VALUE *operand,
                                          const JINJA_CMETA_VALUE *chars,
                                          JINJA_CMETA_VALUE *value) {
  enum { PYTHON_SPACE_FIRST = 0x1c, PYTHON_SPACE_LAST = 0x1f };
  JINJA_CMETA_VALUE string;
  JINJA_CMETA_SCALAR charset;
  JINJA_CMETA_STATUS status = jinja_string_value(provider, operand, &string);
  vstr characters = vstr_from_cstr("");
  int custom = chars != NULL && chars->kind != JINJA_CMETA_VALUE_NONE;
  size_t cursor = 0u, first, last = 0u;
  if (status != JINJA_CMETA_OK) return status;
  if (custom) {
    if (!jinja_value_is_string(chars)) return JINJA_CMETA_ERR_RENDER;
    status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, chars, &charset);
    if (status != JINJA_CMETA_OK) return status;
    characters = vstr_from_buf((const char *)charset.data, charset.size);
    if (vstr_utf8_invalid_offset(characters) != SIZE_MAX) return JINJA_CMETA_ERR_METADATA;
  }
  first = string.string.len;
  /* O(input scalars * charset bytes), O(1) extra storage, bounded by render bytes.
     A complete scalar cannot match inside another valid UTF-8 scalar. */
  while (cursor < string.string.len) {
    unicode_scalar scalar;
    int strip;
    if (unicode_utf8_next(string.string, &cursor, &scalar) != SALTS_UNICODE_OK)
      return JINJA_CMETA_ERR_METADATA;
    strip = custom
        ? vstr_contains(characters, vstr_from_buf(string.string.data + scalar.byte_offset,
                                                  scalar.byte_length))
        : ((scalar.properties & SALTS_UNICODE_PROPERTY_WHITE_SPACE) != 0u ||
           (scalar.value >= PYTHON_SPACE_FIRST && scalar.value <= PYTHON_SPACE_LAST));
    if (!strip) {
      if (first == string.string.len) first = scalar.byte_offset;
      last = cursor;
    }
  }
  *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
      .string_safe = string.string_safe,
      .string = first == string.string.len ? vstr_from_cstr("")
          : vstr_from_buf(string.string.data + first, last - first)};
  if (!string.string_safe && value->string.len == string.string.len) value->identity = string.identity;
  return JINJA_CMETA_OK;
}


static JINJA_CMETA_STATUS jinja_attribute_key(vstr segment, JINJA_CMETA_VALUE *key) {
  enum { DECIMAL_RADIX = 10 };
  size_t cursor = 0u;
  int64_t integer = 0;
  int overflow = 0;
  *key = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING, .string = segment};
  if (segment.len == 0u) return JINJA_CMETA_OK;
  while (cursor < segment.len) {
    unicode_scalar scalar;
    uint32_t digit;
    if (unicode_utf8_next(segment, &cursor, &scalar) != SALTS_UNICODE_OK)
      return JINJA_CMETA_ERR_METADATA;
    if (unicode_decimal_value(scalar.value, &digit) != SALTS_UNICODE_OK)
      return JINJA_CMETA_OK;
    if (integer > (INT64_MAX - (int64_t)digit) / DECIMAL_RADIX) overflow = 1;
    else if (!overflow) integer = integer * DECIMAL_RADIX + (int64_t)digit;
  }
  if (overflow) return JINJA_CMETA_ERR_CAPACITY;
  key->kind = JINJA_CMETA_VALUE_INTEGER;
  key->integer = integer;
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_attribute_parts(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *attribute, JINJA_CMETA_VALUE *parts) {
  JINJA_CMETA_SCALAR scalar = {0};
  JINJA_CMETA_STATUS status;
  size_t count = 1u;
  const size_t offset = provider->shared.collection_value_count;
  *parts = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_LIST};
  if (attribute == NULL || attribute->kind == JINJA_CMETA_VALUE_NONE) return JINJA_CMETA_OK;
  const int string = jinja_value_is_string(attribute);
  if (string) {
    status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, attribute, &scalar);
    if (status != JINJA_CMETA_OK) return status;
    if (vstr_utf8_invalid_offset(vstr_from_buf((const char *)scalar.data, scalar.size)) != SIZE_MAX)
      return JINJA_CMETA_ERR_METADATA;
    for (size_t i = 0u; i < scalar.size; ++i) {
      if (((const char *)scalar.data)[i] == '.') ++count;
      if (count > JINJA_CMETA_MAX_COMPILED_EXPRESSIONS) return JINJA_CMETA_ERR_CAPACITY;
    }
  }
  if (offset > jinja_value_slot_limit(provider) ||
      count > jinja_value_slot_limit(provider) - offset)
    return JINJA_CMETA_ERR_CAPACITY;
  status = jinja_ensure_collection_storage(provider, count);
  if (status != JINJA_CMETA_OK) return status;
  provider->shared.collection_value_count += count;
  if (!string) (*jinja_cmeta_values_at(&provider->shared.values, offset)) = *attribute;
  else {
    const char *text = scalar.size == 0u ? "" : (const char *)scalar.data;
    size_t begin = 0u;
    for (size_t i = 0u; i < count; ++i) {
      size_t end = begin;
      while (end < scalar.size && text[end] != '.') ++end;
      status = jinja_attribute_key(vstr_from_buf(text + begin, end - begin),
                                  jinja_cmeta_values_at(&provider->shared.values, offset + i));
      if (status != JINJA_CMETA_OK) return status;
      begin = end + 1u;
    }
  }
  parts->collection_item_count = count;
  parts->collection_values = jinja_cmeta_values_at(&provider->shared.values, offset);
  return JINJA_CMETA_OK;
}

typedef enum JINJA_CMETA_SUM_PHASE {
  JINJA_CMETA_SUM_INITIAL,
  JINJA_CMETA_SUM_INTEGER,
  JINJA_CMETA_SUM_FLOAT,
  JINJA_CMETA_SUM_GENERIC
} JINJA_CMETA_SUM_PHASE;

static JINJA_CMETA_STATUS jinja_sum_add(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *total, const JINJA_CMETA_VALUE *item,
    JINJA_CMETA_SUM_PHASE *phase, double *correction) {
  if (jinja_value_is_collection(total->kind)) {
    JINJA_CMETA_VALUE next;
    JINJA_CMETA_STATUS status = jinja_add_collections(provider, total, item, &next);
    if (status == JINJA_CMETA_OK) *total = next;
    return status;
  }
  JINJA_CMETA_NUMBER left = {0}, right = {0};
  JINJA_CMETA_STATUS status = jinja_number_from_value(provider->shared.semantics.max_string_bytes, total, &left);
  if (status == JINJA_CMETA_OK) status = jinja_number_from_value(provider->shared.semantics.max_string_bytes, item, &right);
  if (status != JINJA_CMETA_OK) return status;
  if (*phase == JINJA_CMETA_SUM_INITIAL) {
    const int boolean = total->kind == JINJA_CMETA_VALUE_BOOL ||
        (total->kind == JINJA_CMETA_VALUE_BORROWED && total->borrowed.desc != NULL &&
         total->borrowed.desc->kind == CMETA_DATA_BOOL);
    *phase = boolean ? JINJA_CMETA_SUM_GENERIC : left.kind == JINJA_CMETA_NUMBER_FLOAT
        ? JINJA_CMETA_SUM_FLOAT : left.integer >= LONG_MIN && left.integer <= LONG_MAX
        ? JINJA_CMETA_SUM_INTEGER : JINJA_CMETA_SUM_GENERIC;
  }
  /* Python 3.12 leaves the native fast phase when conversion to C long fails.
   * Once left, later floats must not restart compensation. */
  if (*phase != JINJA_CMETA_SUM_GENERIC && right.kind == JINJA_CMETA_NUMBER_INTEGER &&
      (right.integer < LONG_MIN || right.integer > LONG_MAX)) {
    if (*phase == JINJA_CMETA_SUM_FLOAT && *correction != 0.0 && isfinite(*correction))
      left.floating += *correction;
    *correction = 0.0;
    *phase = JINJA_CMETA_SUM_GENERIC;
  }
  if (left.kind == JINJA_CMETA_NUMBER_INTEGER && right.kind == JINJA_CMETA_NUMBER_INTEGER) {
    status = jinja_checked_add(left.integer, right.integer, &total->integer);
    if (status == JINJA_CMETA_OK) {
      total->kind = JINJA_CMETA_VALUE_INTEGER;
      total->identity = (JINJA_CMETA_IDENTITY){0};
    }
    return status;
  }
  const double a = left.kind == JINJA_CMETA_NUMBER_FLOAT ? left.floating : (double)left.integer;
  const double b = right.kind == JINJA_CMETA_NUMBER_FLOAT ? right.floating : (double)right.integer;
  const double sum = a + b;
  /* Neumaier compensation applies to the float phase, as in the Python 3.12 oracle. */
  if (*phase == JINJA_CMETA_SUM_FLOAT && right.kind == JINJA_CMETA_NUMBER_FLOAT)
    *correction += fabs(a) >= fabs(b) ? (a - sum) + b : (b - sum) + a;
  if (*phase == JINJA_CMETA_SUM_INTEGER) *phase = JINJA_CMETA_SUM_FLOAT;
  total->kind = JINJA_CMETA_VALUE_FLOAT;
  total->floating = sum;
  total->identity = (JINJA_CMETA_IDENTITY){0};
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_project_attribute(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *parts, const JINJA_CMETA_VALUE *default_value, JINJA_CMETA_VALUE *item) {
  for (size_t p = 0u; p < parts->collection_item_count; ++p) {
    JINJA_CMETA_VALUE projected;
    JINJA_CMETA_STATUS status = jinja_lookup_item(provider, item, &parts->collection_values[p], 0u, &projected);
    if (status != JINJA_CMETA_OK) return status;
    *item = default_value != NULL && projected.kind == JINJA_CMETA_VALUE_UNDEFINED
        ? *default_value : projected;
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_join_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand,
    const JINJA_CMETA_VALUE *delimiter, const JINJA_CMETA_VALUE *attribute, JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_VALUE parts, list, separator, item;
  JINJA_CMETA_STATUS status = jinja_attribute_parts(provider, attribute, &parts);
  size_t offset, count, start;
  int safe;
  if (status != JINJA_CMETA_OK) return status;
  status = jinja_materialize_list(provider, operand, &list);
  if (status != JINJA_CMETA_OK) return status;
  offset = provider->shared.collection_value_count;
  count = list.collection_item_count;
  if (offset > jinja_value_slot_limit(provider) || count > jinja_value_slot_limit(provider) - offset)
    return JINJA_CMETA_ERR_CAPACITY;
  status = jinja_ensure_collection_storage(provider, count);
  if (status != JINJA_CMETA_OK) return status;
  provider->shared.collection_value_count += count;
  item = delimiter != NULL ? *delimiter
      : (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING, .string = vstr_from_cstr("")};
  status = jinja_string_value(provider, &item, &separator);
  if (status != JINJA_CMETA_OK) return status;
  if (vstr_utf8_invalid_offset(separator.string) != SIZE_MAX) return JINJA_CMETA_ERR_METADATA;
  safe = separator.string_safe;
  /* Conversion snapshots must precede final output: both use the same fixed byte storage. */
  for (size_t i = 0u; i < count; ++i) {
    JINJA_CMETA_VALUE *text = jinja_cmeta_values_at(&provider->shared.values, offset + i);
    item = list.collection_values[i];
    status = jinja_project_attribute(provider, &parts, NULL, &item);
    if (status == JINJA_CMETA_OK) status = jinja_string_value(provider, &item, text);
    if (status != JINJA_CMETA_OK) return status;
    if (vstr_utf8_invalid_offset(text->string) != SIZE_MAX) return JINJA_CMETA_ERR_METADATA;
    safe = safe || text->string_safe;
  }
  safe = provider->autoescape && safe;
  if (safe) {
    item = separator;
    status = jinja_safety_value(provider, &item, JINJA_CMETA_EXPRESSION_ESCAPE, &separator);
    if (status != JINJA_CMETA_OK) return status;
    for (size_t i = 0u; i < count; ++i) {
      item = (*jinja_cmeta_values_at(&provider->shared.values, offset + i));
      status = jinja_safety_value(provider, &item, JINJA_CMETA_EXPRESSION_ESCAPE,
                                  jinja_cmeta_values_at(&provider->shared.values, offset + i));
      if (status != JINJA_CMETA_OK) return status;
    }
  }
  start = provider->shared.slice_byte_count;
  for (size_t i = 0u; i < count; ++i) {
    const vstr text = (*jinja_cmeta_values_at(&provider->shared.values, offset + i)).string;
    if (i != 0u && jinja_concat_write(separator.string.data, separator.string.len, provider) != 0)
      return provider->shared.status;
    if (jinja_concat_write(text.data, text.len, provider) != 0) return provider->shared.status;
  }
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING, .string_safe = safe,
      .string = provider->shared.slice_byte_count == start ? vstr_from_cstr("")
          : vstr_from_buf(provider->shared.slice_bytes + start, provider->shared.slice_byte_count - start)};
  if (!safe && count == 1u && !(*jinja_cmeta_values_at(&provider->shared.values, offset)).string_safe)
    result->identity = (*jinja_cmeta_values_at(&provider->shared.values, offset)).identity;
  return JINJA_CMETA_OK;
}

/* CPython's numeric fast accumulators box a fresh result even without items;
 * generic starts (including bool and integers outside C long) are returned as-is. */
static JINJA_CMETA_STATUS jinja_sum_empty(JINJA_CMETA_PROVIDER *provider, JINJA_CMETA_VALUE *value) {
  if (value->kind != JINJA_CMETA_VALUE_INTEGER && value->kind != JINJA_CMETA_VALUE_FLOAT &&
      !(value->kind == JINJA_CMETA_VALUE_BORROWED && value->borrowed.desc != NULL &&
        (value->borrowed.desc->kind == CMETA_DATA_SINT || value->borrowed.desc->kind == CMETA_DATA_UINT ||
         value->borrowed.desc->kind == CMETA_DATA_FLOAT))) return JINJA_CMETA_OK;
  JINJA_CMETA_SCALAR scalar;
  JINJA_CMETA_STATUS status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, value, &scalar);
  if (status != JINJA_CMETA_OK) return status;
  if (scalar.kind == JINJA_CMETA_SCALAR_FLOAT)
    *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_FLOAT, .floating = scalar.floating};
  else if (scalar.kind == JINJA_CMETA_SCALAR_SINT && scalar.sint >= LONG_MIN && scalar.sint <= LONG_MAX)
    *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_INTEGER, .integer = scalar.sint};
  else if (scalar.kind == JINJA_CMETA_SCALAR_UINT && scalar.uint <= (uint64_t)LONG_MAX)
    *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_INTEGER, .integer = (int64_t)scalar.uint};
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_sum_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand,
    const JINJA_CMETA_VALUE *attribute, const JINJA_CMETA_VALUE *start, JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_VALUE parts, list, total;
  double correction = 0.0;
  JINJA_CMETA_SUM_PHASE phase = JINJA_CMETA_SUM_INITIAL;
  JINJA_CMETA_STATUS status = jinja_attribute_parts(provider, attribute, &parts);
  if (status != JINJA_CMETA_OK) return status;
  total = start != NULL ? *start : (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_INTEGER, .integer = 0};
  if (jinja_value_is_string(&total)) return JINJA_CMETA_ERR_RENDER;
  status = jinja_materialize_list(provider, operand, &list);
  if (status != JINJA_CMETA_OK) return status;
  for (size_t i = 0u; i < list.collection_item_count; ++i) {
    JINJA_CMETA_VALUE item = list.collection_values[i];
    status = jinja_project_attribute(provider, &parts, NULL, &item);
    if (status != JINJA_CMETA_OK) return status;
    status = jinja_sum_add(provider, &total, &item, &phase, &correction);
    if (status != JINJA_CMETA_OK) return status;
  }
  if (total.kind == JINJA_CMETA_VALUE_FLOAT && correction != 0.0 && isfinite(correction))
    total.floating += correction;
  if (list.collection_item_count == 0u) {
    status = jinja_sum_empty(provider, &total);
    if (status != JINJA_CMETA_OK) return status;
  }
  *result = total;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_minmax_key(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *parts, int case_sensitive, JINJA_CMETA_VALUE *item) {
  JINJA_CMETA_STATUS status = jinja_project_attribute(provider, parts, NULL, item);
  if (status != JINJA_CMETA_OK || case_sensitive || !jinja_value_is_string(item)) return status;
  return jinja_case_value(provider, item, SALTS_UNICODE_CASE_LOWER, item);
}

static JINJA_CMETA_STATUS jinja_minmax_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, const JINJA_CMETA_VALUE *case_value,
    const JINJA_CMETA_VALUE *attribute, int maximum, JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_VALUE parts, list, candidate, candidate_key;
  int case_sensitive = 0;
  JINJA_CMETA_STATUS status = jinja_attribute_parts(provider, attribute, &parts);
  if (status != JINJA_CMETA_OK) return status;
  if (case_value != NULL) {
    status = jinja_value_truthy(provider, case_value, &case_sensitive);
    if (status != JINJA_CMETA_OK) return status;
  }
  status = jinja_materialize_list(provider, operand, &list);
  if (status != JINJA_CMETA_OK) return status;
  if (list.collection_item_count == 0u) {
    *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
    return JINJA_CMETA_OK;
  }
  candidate = list.collection_values[0];
  candidate_key = candidate;
  status = jinja_minmax_key(provider, &parts, case_sensitive, &candidate_key);
  for (size_t i = 1u; status == JINJA_CMETA_OK && i < list.collection_item_count; ++i) {
    JINJA_CMETA_VALUE item = list.collection_values[i];
    JINJA_CMETA_VALUE item_key = item;
    int selected = 0;
    status = jinja_minmax_key(provider, &parts, case_sensitive, &item_key);
    if (status == JINJA_CMETA_OK)
      status = jinja_compare_values(&provider->shared.semantics, &item_key, &candidate_key,
          maximum ? JINJA_CMETA_COMPARISON_GREATER : JINJA_CMETA_COMPARISON_LESS, 0u, &selected);
    if (status == JINJA_CMETA_OK && selected) {
      candidate = item;
      candidate_key = item_key;
    }
  }
  if (status == JINJA_CMETA_OK) *result = candidate;
  return status;
}

static JINJA_CMETA_STATUS jinja_sort_attribute_parts(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *attribute, JINJA_CMETA_VALUE **parts, size_t *count) {
  JINJA_CMETA_SCALAR scalar = {0};
  JINJA_CMETA_STATUS status;
  *parts = NULL;
  *count = 0u;
  if (attribute == NULL || attribute->kind == JINJA_CMETA_VALUE_NONE) return JINJA_CMETA_OK;
  if (!jinja_value_is_string(attribute)) {
    *parts = (JINJA_CMETA_VALUE *)jinja_provider_zero(provider, 1u, sizeof(**parts));
    if (*parts == NULL) return provider->shared.status;
    status = jinja_attribute_parts(provider, attribute, *parts);
    if (status == JINJA_CMETA_OK) *count = 1u;
    return status;
  }
  status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, attribute, &scalar);
  if (status != JINJA_CMETA_OK) return status;
  const vstr text = vstr_from_buf((const char *)scalar.data, scalar.size);
  if (vstr_utf8_invalid_offset(text) != SIZE_MAX) return JINJA_CMETA_ERR_METADATA;
  size_t part_count = 1u;
  for (size_t i = 0u; i < text.len; ++i) {
    if (text.data[i] == ',') {
      if (part_count == JINJA_CMETA_MAX_COMPILED_EXPRESSIONS) return JINJA_CMETA_ERR_CAPACITY;
      ++part_count;
    }
  }
  *parts = (JINJA_CMETA_VALUE *)jinja_provider_zero(provider, part_count, sizeof(**parts));
  if (*parts == NULL) return provider->shared.status;
  size_t begin = 0u;
  for (size_t i = 0u; i < part_count; ++i) {
    size_t end = begin;
    while (end < text.len && text.data[end] != ',') ++end;
    const JINJA_CMETA_VALUE segment = {.kind = JINJA_CMETA_VALUE_STRING,
        .string = vstr_from_buf(text.data + begin, end - begin)};
    status = jinja_attribute_parts(provider, &segment, &(*parts)[i]);
    if (status != JINJA_CMETA_OK) return status;
    begin = end + 1u;
  }
  *count = part_count;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_sort_key(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *parts, size_t part_count, int case_sensitive,
    const JINJA_CMETA_VALUE *item, JINJA_CMETA_VALUE *key) {
  for (size_t i = 0u; i < (part_count == 0u ? 1u : part_count); ++i) {
    key[i] = *item;
    JINJA_CMETA_STATUS status = part_count == 0u ? JINJA_CMETA_OK
        : jinja_project_attribute(provider, &parts[i], NULL, &key[i]);
    if (status != JINJA_CMETA_OK) return status;
    if (!case_sensitive && jinja_value_is_string(&key[i])) {
      status = jinja_case_value(provider, &key[i], SALTS_UNICODE_CASE_LOWER, &key[i]);
      if (status != JINJA_CMETA_OK) return status;
    }
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_sort_before(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *left, const JINJA_CMETA_VALUE *right, size_t key_count,
    int reverse, int *before) {
  *before = 0;
  for (size_t i = 0u; i < key_count; ++i) {
    int ordered = 0;
    JINJA_CMETA_STATUS status = jinja_compare_values(&provider->shared.semantics, &left[i], &right[i],
        reverse ? JINJA_CMETA_COMPARISON_LESS : JINJA_CMETA_COMPARISON_GREATER, 0u, &ordered);
    if (status != JINJA_CMETA_OK) return status;
    if (ordered) {
      *before = 1;
      return JINJA_CMETA_OK;
    }
    status = jinja_compare_values(&provider->shared.semantics, &left[i], &right[i],
        reverse ? JINJA_CMETA_COMPARISON_GREATER : JINJA_CMETA_COMPARISON_LESS, 0u, &ordered);
    if (status != JINJA_CMETA_OK) return status;
    if (ordered) return JINJA_CMETA_OK;
  }
  return JINJA_CMETA_OK;
}

/* Stable insertion sort keeps chained Jinja sorts deterministic. It is O(n^2)
 * comparisons and O(n * attributes) render-owned slots, both independently bounded. */
static JINJA_CMETA_STATUS jinja_sort_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, const JINJA_CMETA_VALUE *reverse_value,
    const JINJA_CMETA_VALUE *case_value, const JINJA_CMETA_VALUE *attribute,
    JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_VALUE *parts = NULL, list;
  size_t part_count, key_count, slots_per_item;
  int reverse = 0, case_sensitive = 0;
  JINJA_CMETA_STATUS status = jinja_sort_attribute_parts(provider, attribute, &parts, &part_count);
  if (status != JINJA_CMETA_OK) goto cleanup;
  if (reverse_value != NULL) {
    status = jinja_value_truthy(provider, reverse_value, &reverse);
    if (status != JINJA_CMETA_OK) goto cleanup;
  }
  if (case_value != NULL) {
    status = jinja_value_truthy(provider, case_value, &case_sensitive);
    if (status != JINJA_CMETA_OK) goto cleanup;
  }
  status = jinja_materialize_list(provider, operand, &list);
  if (status != JINJA_CMETA_OK) goto cleanup;
  key_count = part_count == 0u ? 1u : part_count;
  if (list.collection_item_count == 0u) {
    *result = list;
    goto cleanup;
  }
  slots_per_item = key_count + 1u;
  if (list.collection_item_count >
      (jinja_value_slot_limit(provider) - provider->shared.collection_value_count) / slots_per_item) {
    status = JINJA_CMETA_ERR_CAPACITY;
    goto cleanup;
  }
  status = jinja_ensure_collection_storage(provider, list.collection_item_count * slots_per_item);
  if (status != JINJA_CMETA_OK) goto cleanup;
  JINJA_CMETA_VALUE *sorted = jinja_cmeta_values_at(&provider->shared.values,
      provider->shared.collection_value_count);
  JINJA_CMETA_VALUE *keys = sorted + list.collection_item_count;
  provider->shared.collection_value_count += list.collection_item_count * slots_per_item;
  for (size_t i = 0u; i < list.collection_item_count; ++i) {
    sorted[i] = list.collection_values[i];
    status = jinja_sort_key(provider, parts, part_count, case_sensitive, &sorted[i],
        keys + i * key_count);
    if (status != JINJA_CMETA_OK) goto cleanup;
  }
  for (size_t i = 1u; i < list.collection_item_count; ++i) {
    size_t cursor = i;
    while (cursor != 0u) {
      int move = 0;
      status = jinja_sort_before(provider, keys + (cursor - 1u) * key_count,
          keys + cursor * key_count, key_count, reverse, &move);
      if (status != JINJA_CMETA_OK || !move) break;
      JINJA_CMETA_VALUE item = sorted[cursor];
      sorted[cursor] = sorted[cursor - 1u];
      sorted[cursor - 1u] = item;
      for (size_t key = 0u; key < key_count; ++key) {
        item = keys[cursor * key_count + key];
        keys[cursor * key_count + key] = keys[(cursor - 1u) * key_count + key];
        keys[(cursor - 1u) * key_count + key] = item;
      }
      --cursor;
    }
    if (status != JINJA_CMETA_OK) goto cleanup;
  }
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_LIST,
      .collection_item_count = list.collection_item_count, .collection_values = sorted};
cleanup:
  jinja_cmeta_memory_drop(parts);
  return status;
}

static JINJA_CMETA_STATUS jinja_dictsort_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, const JINJA_CMETA_VALUE *case_value,
    const JINJA_CMETA_VALUE *by_value, const JINJA_CMETA_VALUE *reverse_value,
    JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_VALUE keys_list, by_string;
  size_t key_position = 0u;
  int case_sensitive = 0, reverse = 0;
  JINJA_CMETA_STATUS status;
  if (operand->kind != JINJA_CMETA_VALUE_DICT) return JINJA_CMETA_ERR_RENDER;
  if (case_value != NULL) {
    status = jinja_value_truthy(provider, case_value, &case_sensitive);
    if (status != JINJA_CMETA_OK) return status;
  }
  if (reverse_value != NULL) {
    status = jinja_value_truthy(provider, reverse_value, &reverse);
    if (status != JINJA_CMETA_OK) return status;
  }
  if (by_value != NULL) {
    status = jinja_string_value(provider, (JINJA_CMETA_VALUE *)by_value, &by_string);
    if (status != JINJA_CMETA_OK || vstr_utf8_invalid_offset(by_string.string) != SIZE_MAX)
      return status != JINJA_CMETA_OK ? status : JINJA_CMETA_ERR_METADATA;
    if (vstr_eq(by_string.string, vstr_from_cstr("key"))) key_position = 0u;
    else if (vstr_eq(by_string.string, vstr_from_cstr("value"))) key_position = 1u;
    else return JINJA_CMETA_ERR_RENDER;
  }
  status = jinja_materialize_list(provider, operand, &keys_list);
  if (status != JINJA_CMETA_OK) return status;
  if (keys_list.collection_item_count == 0u) {
    *result = keys_list;
    return JINJA_CMETA_OK;
  }
  if (keys_list.collection_item_count >
      (jinja_value_slot_limit(provider) - provider->shared.collection_value_count) / 4u)
    return JINJA_CMETA_ERR_CAPACITY;
  status = jinja_ensure_collection_storage(provider, keys_list.collection_item_count * 4u);
  if (status != JINJA_CMETA_OK) return status;
  JINJA_CMETA_VALUE *items = jinja_cmeta_values_at(&provider->shared.values,
      provider->shared.collection_value_count);
  JINJA_CMETA_VALUE *pairs = items + keys_list.collection_item_count;
  JINJA_CMETA_VALUE *sort_keys = pairs + keys_list.collection_item_count * 2u;
  provider->shared.collection_value_count += keys_list.collection_item_count * 4u;
  for (size_t i = 0u; i < keys_list.collection_item_count; ++i) {
    pairs[i * 2u] = keys_list.collection_values[i];
    status = jinja_lookup_item(provider, operand, &pairs[i * 2u], 0u, &pairs[i * 2u + 1u]);
    if (status != JINJA_CMETA_OK) return status;
    items[i] = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_TUPLE,
        .collection_values = pairs + i * 2u, .collection_item_count = 2u};
    sort_keys[i] = pairs[i * 2u + key_position];
    if (!case_sensitive && jinja_value_is_string(&sort_keys[i])) {
      status = jinja_case_value(provider, &sort_keys[i], SALTS_UNICODE_CASE_LOWER, &sort_keys[i]);
      if (status != JINJA_CMETA_OK) return status;
    }
  }
  for (size_t i = 1u; i < keys_list.collection_item_count; ++i) {
    size_t cursor = i;
    while (cursor != 0u) {
      int move = 0;
      status = jinja_sort_before(provider, &sort_keys[cursor - 1u], &sort_keys[cursor], 1u, reverse, &move);
      if (status != JINJA_CMETA_OK || !move) break;
      JINJA_CMETA_VALUE item = items[cursor];
      items[cursor] = items[cursor - 1u];
      items[cursor - 1u] = item;
      item = sort_keys[cursor];
      sort_keys[cursor] = sort_keys[cursor - 1u];
      sort_keys[cursor - 1u] = item;
      --cursor;
    }
    if (status != JINJA_CMETA_OK) return status;
  }
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_LIST,
      .collection_values = items, .collection_item_count = keys_list.collection_item_count};
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_groupby_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, const JINJA_CMETA_VALUE *attribute,
    const JINJA_CMETA_VALUE *default_value, const JINJA_CMETA_VALUE *case_value,
    JINJA_CMETA_VALUE *result) {
  enum { GROUPBY_VALUE_SLOTS = 5 };
  JINJA_CMETA_VALUE parts;
  JINJA_CMETA_VALUE list;
  JINJA_CMETA_VALUE *sorted;
  JINJA_CMETA_VALUE *keys;
  JINJA_CMETA_VALUE *groups;
  JINJA_CMETA_VALUE *pairs;
  size_t group_count = 0u;
  int case_sensitive = 0;
  JINJA_CMETA_STATUS status;

  if (attribute == NULL) return JINJA_CMETA_ERR_RENDER;
  status = jinja_attribute_parts(provider, attribute, &parts);
  if (status != JINJA_CMETA_OK) return status;
  if (case_value != NULL) {
    status = jinja_value_truthy(provider, case_value, &case_sensitive);
    if (status != JINJA_CMETA_OK) return status;
  }
  status = jinja_materialize_list(provider, operand, &list);
  if (status != JINJA_CMETA_OK) return status;
  if (list.collection_item_count == 0u) {
    *result = list;
    return JINJA_CMETA_OK;
  }
  if (list.collection_item_count >
      (jinja_value_slot_limit(provider) - provider->shared.collection_value_count) / GROUPBY_VALUE_SLOTS)
    return JINJA_CMETA_ERR_CAPACITY;
  status = jinja_ensure_collection_storage(provider,
      list.collection_item_count * GROUPBY_VALUE_SLOTS);
  if (status != JINJA_CMETA_OK) return status;
  sorted = jinja_cmeta_values_at(&provider->shared.values, provider->shared.collection_value_count);
  keys = sorted + list.collection_item_count;
  groups = keys + list.collection_item_count;
  pairs = groups + list.collection_item_count;
  provider->shared.collection_value_count += list.collection_item_count * GROUPBY_VALUE_SLOTS;
  for (size_t i = 0u; i < list.collection_item_count; ++i) {
    sorted[i] = list.collection_values[i];
    keys[i] = sorted[i];
    status = jinja_project_attribute(provider, &parts, default_value, &keys[i]);
    if (status == JINJA_CMETA_OK && !case_sensitive && jinja_value_is_string(&keys[i]))
      status = jinja_case_value(provider, &keys[i], SALTS_UNICODE_CASE_LOWER, &keys[i]);
    if (status != JINJA_CMETA_OK) return status;
  }
  for (size_t i = 1u; i < list.collection_item_count; ++i) {
    size_t cursor = i;
    while (cursor != 0u) {
      int move = 0;
      status = jinja_sort_before(provider, &keys[cursor - 1u], &keys[cursor], 1u, 0, &move);
      if (status != JINJA_CMETA_OK || !move) break;
      JINJA_CMETA_VALUE item = sorted[cursor];
      sorted[cursor] = sorted[cursor - 1u];
      sorted[cursor - 1u] = item;
      item = keys[cursor];
      keys[cursor] = keys[cursor - 1u];
      keys[cursor - 1u] = item;
      --cursor;
    }
    if (status != JINJA_CMETA_OK) return status;
  }
  for (size_t begin = 0u; begin < list.collection_item_count;) {
    size_t end = begin + 1u;
    while (end < list.collection_item_count) {
      int equal = 0;
      status = jinja_container_equal(&provider->shared.semantics, &keys[begin], &keys[end], 0u, &equal);
      if (status != JINJA_CMETA_OK) return status;
      if (!equal) break;
      ++end;
    }
    pairs[group_count * 2u] = sorted[begin];
    status = jinja_project_attribute(provider, &parts, default_value, &pairs[group_count * 2u]);
    if (status != JINJA_CMETA_OK) return status;
    pairs[group_count * 2u + 1u] = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_LIST,
        .collection_item_count = end - begin, .collection_values = sorted + begin};
    groups[group_count] = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_TUPLE,
        .identity = {.source = &jinja_groupby_identity}, .collection_item_count = 2u,
        .collection_values = pairs + group_count * 2u};
    ++group_count;
    begin = end;
  }
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_LIST,
      .collection_item_count = group_count, .collection_values = groups};
  return JINJA_CMETA_OK;
}

static uint64_t jinja_random_next(JINJA_CMETA_PROVIDER *provider) {
  uint64_t state = provider->random_state;
  if (state == 0u) {
    state = (uint64_t)(uintptr_t)provider ^ ((uint64_t)(uintptr_t)provider->instance << 1u) ^
        (uint64_t)clock();
    if (state == 0u) state = UINT64_C(0x9e3779b97f4a7c15);
  }
  state += UINT64_C(0x9e3779b97f4a7c15);
  provider->random_state = state;
  uint64_t value = state;
  value = (value ^ (value >> 30u)) * UINT64_C(0xbf58476d1ce4e5b9);
  value = (value ^ (value >> 27u)) * UINT64_C(0x94d049bb133111eb);
  return value ^ (value >> 31u);
}

static JINJA_CMETA_STATUS jinja_random_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_VALUE length;
  uint64_t bound;
  uint64_t limit;
  uint64_t sample;
  JINJA_CMETA_STATUS status;
  if (!jinja_value_is_collection(operand->kind) && operand->kind != JINJA_CMETA_VALUE_RANGE &&
      !jinja_value_is_string(operand))
    return JINJA_CMETA_ERR_RENDER;
  status = jinja_value_length(provider, operand, &length);
  if (status != JINJA_CMETA_OK) return status;
  if (length.integer == 0) {
    *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
    return JINJA_CMETA_OK;
  }
  if (length.integer < 0) return JINJA_CMETA_ERR_RENDER;
  bound = (uint64_t)length.integer;
  limit = UINT64_MAX - UINT64_MAX % bound;
  do sample = jinja_random_next(provider); while (sample >= limit);
  JINJA_CMETA_VALUE key = {.kind = JINJA_CMETA_VALUE_INTEGER, .integer = (int64_t)(sample % bound)};
  return jinja_lookup_item(provider, operand, &key, 0u, result);
}

static JINJA_CMETA_STATUS jinja_pprint_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, JINJA_CMETA_VALUE *result) {
  const size_t start = provider->shared.slice_byte_count;
  JINJA_CMETA_STATUS status = jinja_dump_value_repr(provider, operand, 0u,
      jinja_concat_write, provider);
  if (status != JINJA_CMETA_OK) return status;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
      .string = vstr_from_buf(provider->shared.slice_bytes + start,
          provider->shared.slice_byte_count - start)};
  return JINJA_CMETA_OK;
}

static int jinja_striptags_space(unicode_scalar scalar) {
  return (scalar.properties & SALTS_UNICODE_PROPERTY_WHITE_SPACE) != 0u ||
      (scalar.value >= 0x1cu && scalar.value <= 0x1fu);
}

static int jinja_striptags_scalar_space(uint32_t scalar) {
  return (scalar >= 0x09u && scalar <= 0x0du) ||
      (scalar >= 0x1cu && scalar <= 0x20u) || scalar == 0x85u || scalar == 0xa0u ||
      scalar == 0x1680u || (scalar >= 0x2000u && scalar <= 0x200au) ||
      scalar == 0x2028u || scalar == 0x2029u || scalar == 0x202fu ||
      scalar == 0x205fu || scalar == 0x3000u;
}

static size_t jinja_striptags_utf8(uint32_t scalar, char output[4]) {
  if (scalar <= 0x7fu) {
    output[0] = (char)scalar;
    return 1u;
  }
  if (scalar <= 0x7ffu) {
    output[0] = (char)(0xc0u | (scalar >> 6u));
    output[1] = (char)(0x80u | (scalar & 0x3fu));
    return 2u;
  }
  if (scalar <= 0xffffu) {
    output[0] = (char)(0xe0u | (scalar >> 12u));
    output[1] = (char)(0x80u | ((scalar >> 6u) & 0x3fu));
    output[2] = (char)(0x80u | (scalar & 0x3fu));
    return 3u;
  }
  output[0] = (char)(0xf0u | (scalar >> 18u));
  output[1] = (char)(0x80u | ((scalar >> 12u) & 0x3fu));
  output[2] = (char)(0x80u | ((scalar >> 6u) & 0x3fu));
  output[3] = (char)(0x80u | (scalar & 0x3fu));
  return 4u;
}

static int jinja_striptags_entity(vstr name, uint32_t *scalar) {
  uint64_t value = 0u;
  size_t index = 0u;
  unsigned base = 10u;
  if (name.len != 0u && name.data[0] == '#') {
    index = 1u;
    if (index < name.len && (name.data[index] == 'x' || name.data[index] == 'X')) {
      base = 16u;
      ++index;
    }
    if (index == name.len) return 0;
    for (; index < name.len; ++index) {
      unsigned digit;
      const unsigned char c = (unsigned char)name.data[index];
      if (c >= '0' && c <= '9') digit = c - '0';
      else if (base == 16u && c >= 'a' && c <= 'f') digit = c - 'a' + 10u;
      else if (base == 16u && c >= 'A' && c <= 'F') digit = c - 'A' + 10u;
      else return 0;
      if (digit >= base || value > (UINT32_MAX - digit) / base) return 0;
      value = value * base + digit;
    }
    *scalar = value == 0u || value > 0x10ffffu ||
        (value >= 0xd800u && value <= 0xdfffu) ? 0xfffdu : (uint32_t)value;
    return 1;
  }
  if (vstr_eq(name, vstr_from_cstr("amp"))) *scalar = '&';
  else if (vstr_eq(name, vstr_from_cstr("lt"))) *scalar = '<';
  else if (vstr_eq(name, vstr_from_cstr("gt"))) *scalar = '>';
  else if (vstr_eq(name, vstr_from_cstr("quot"))) *scalar = '"';
  else if (vstr_eq(name, vstr_from_cstr("apos"))) *scalar = '\'';
  else if (vstr_eq(name, vstr_from_cstr("nbsp"))) *scalar = 0x00a0u;
  else if (vstr_eq(name, vstr_from_cstr("laquo"))) *scalar = 0x00abu;
  else if (vstr_eq(name, vstr_from_cstr("raquo"))) *scalar = 0x00bbu;
  else if (vstr_eq(name, vstr_from_cstr("copy"))) *scalar = 0x00a9u;
  else if (vstr_eq(name, vstr_from_cstr("reg"))) *scalar = 0x00aeu;
  else if (vstr_eq(name, vstr_from_cstr("trade"))) *scalar = 0x2122u;
  else if (vstr_eq(name, vstr_from_cstr("hellip"))) *scalar = 0x2026u;
  else if (vstr_eq(name, vstr_from_cstr("ndash"))) *scalar = 0x2013u;
  else if (vstr_eq(name, vstr_from_cstr("mdash"))) *scalar = 0x2014u;
  else return 0;
  return 1;
}

static JINJA_CMETA_STATUS jinja_striptags_write_scalar(JINJA_CMETA_PROVIDER *provider,
    unicode_scalar scalar, const char *bytes, size_t size, int *pending_space, int *emitted) {
  if (jinja_striptags_space(scalar)) {
    if (*emitted) *pending_space = 1;
    return JINJA_CMETA_OK;
  }
  if (*pending_space) {
    if (jinja_concat_write(" ", 1u, provider) != 0) return provider->shared.status;
    *pending_space = 0;
  }
  if (jinja_concat_write(bytes, size, provider) != 0) return provider->shared.status;
  *emitted = 1;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_striptags_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_VALUE string;
  JINJA_CMETA_STATUS status = jinja_string_value(provider, operand, &string);
  size_t cursor = 0u;
  const size_t start = provider->shared.slice_byte_count;
  int pending_space = 0;
  int emitted = 0;
  if (status != JINJA_CMETA_OK) return status;
  if (vstr_utf8_invalid_offset(string.string) != SIZE_MAX) return JINJA_CMETA_ERR_METADATA;
  while (cursor < string.string.len) {
    if (cursor + 4u <= string.string.len &&
        memcmp(string.string.data + cursor, "<!--", 4u) == 0) {
      size_t end = cursor + 4u;
      while (end + 3u <= string.string.len &&
             memcmp(string.string.data + end, "-->", 3u) != 0) ++end;
      if (end + 3u <= string.string.len) {
        cursor = end + 3u;
        continue;
      }
    }
    if (string.string.data[cursor] == '<') {
      size_t end = cursor + 1u;
      while (end < string.string.len && string.string.data[end] != '>') ++end;
      if (end < string.string.len) {
        cursor = end + 1u;
        continue;
      }
    }
    if (string.string.data[cursor] == '&') {
      size_t end = cursor + 1u;
      while (end < string.string.len && string.string.data[end] != ';' && end - cursor <= 32u) ++end;
      if (end < string.string.len && string.string.data[end] == ';') {
        uint32_t decoded;
        if (jinja_striptags_entity(vstr_from_buf(string.string.data + cursor + 1u, end - cursor - 1u),
                                  &decoded)) {
          char encoded[4];
          const size_t size = jinja_striptags_utf8(decoded, encoded);
          unicode_scalar scalar = {.value = decoded,
              .properties = jinja_striptags_scalar_space(decoded)
                  ? SALTS_UNICODE_PROPERTY_WHITE_SPACE : SALTS_UNICODE_PROPERTY_NONE};
          status = jinja_striptags_write_scalar(provider, scalar, encoded, size, &pending_space, &emitted);
          if (status != JINJA_CMETA_OK) return status;
          cursor = end + 1u;
          continue;
        }
      }
    }
    unicode_scalar scalar;
    const size_t before = cursor;
    if (unicode_utf8_next(string.string, &cursor, &scalar) != SALTS_UNICODE_OK)
      return JINJA_CMETA_ERR_METADATA;
    status = jinja_striptags_write_scalar(provider, scalar, string.string.data + before,
        cursor - before, &pending_space, &emitted);
    if (status != JINJA_CMETA_OK) return status;
  }
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
      .string = vstr_from_buf(provider->shared.slice_bytes + start,
          provider->shared.slice_byte_count - start)};
  return JINJA_CMETA_OK;
}

typedef struct JINJA_CMETA_JSON_ENTRY {
  JINJA_CMETA_VALUE key;
  JINJA_CMETA_VALUE value;
} JINJA_CMETA_JSON_ENTRY;

static JINJA_CMETA_STATUS jinja_json_write(JINJA_CMETA_PROVIDER *provider,
                                           const char *text, size_t size) {
  if (jinja_concat_write(text, size, provider) != 0) return provider->shared.status;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_json_escape_u16(JINJA_CMETA_PROVIDER *provider, uint16_t value) {
  static const char hex[] = "0123456789abcdef";
  const char escaped[] = {'\\', 'u', hex[(value >> 12u) & 0x0fu], hex[(value >> 8u) & 0x0fu],
                          hex[(value >> 4u) & 0x0fu], hex[value & 0x0fu]};
  return jinja_json_write(provider, escaped, sizeof(escaped));
}

static JINJA_CMETA_STATUS jinja_json_string(JINJA_CMETA_PROVIDER *provider, vstr string) {
  size_t cursor = 0u;
  JINJA_CMETA_STATUS status;

  if (!vstr_is_valid(string) || vstr_utf8_invalid_offset(string) != SIZE_MAX)
    return JINJA_CMETA_ERR_METADATA;
  status = jinja_json_write(provider, "\"", 1u);
  while (status == JINJA_CMETA_OK && cursor < string.len) {
    unicode_scalar scalar;
    const size_t before = cursor;
    if (unicode_utf8_next(string, &cursor, &scalar) != SALTS_UNICODE_OK)
      return JINJA_CMETA_ERR_METADATA;
    switch (scalar.value) {
    case '\b': status = jinja_json_write(provider, "\\b", 2u); break;
    case '\t': status = jinja_json_write(provider, "\\t", 2u); break;
    case '\n': status = jinja_json_write(provider, "\\n", 2u); break;
    case '\f': status = jinja_json_write(provider, "\\f", 2u); break;
    case '\r': status = jinja_json_write(provider, "\\r", 2u); break;
    case '"': status = jinja_json_write(provider, "\\\"", 2u); break;
    case '\\': status = jinja_json_write(provider, "\\\\", 2u); break;
    case '\'': status = jinja_json_write(provider, "\\u0027", 6u); break;
    case '&': status = jinja_json_write(provider, "\\u0026", 6u); break;
    case '<': status = jinja_json_write(provider, "\\u003c", 6u); break;
    case '>': status = jinja_json_write(provider, "\\u003e", 6u); break;
    default:
      if (scalar.value < 0x20u) status = jinja_json_escape_u16(provider, (uint16_t)scalar.value);
      else if (scalar.value <= 0x7fu)
        status = jinja_json_write(provider, string.data + before, cursor - before);
      else if (scalar.value <= 0xffffu)
        status = jinja_json_escape_u16(provider, (uint16_t)scalar.value);
      else {
        const uint32_t pair = scalar.value - 0x10000u;
        status = jinja_json_escape_u16(provider, (uint16_t)(0xd800u + (pair >> 10u)));
        if (status == JINJA_CMETA_OK)
          status = jinja_json_escape_u16(provider, (uint16_t)(0xdc00u + (pair & 0x3ffu)));
      }
      break;
    }
  }
  if (status == JINJA_CMETA_OK) status = jinja_json_write(provider, "\"", 1u);
  return status;
}

static JINJA_CMETA_STATUS jinja_json_float_text(double value, char output[64], size_t *size) {
  int written;
  size_t length;

  if (!isfinite(value) || output == NULL || size == NULL) return JINJA_CMETA_ERR_RENDER;
  written = snprintf(output, 64u, "%.17g", value);
  if (written < 0 || written >= 64) return JINJA_CMETA_ERR_RENDER;
  length = (size_t)written;
  if (strchr(output, '.') == NULL && strchr(output, 'e') == NULL && strchr(output, 'E') == NULL) {
    if (length + 2u >= 64u) return JINJA_CMETA_ERR_RENDER;
    output[length++] = '.';
    output[length++] = '0';
    output[length] = '\0';
  }
  *size = length;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_json_scalar(JINJA_CMETA_PROVIDER *provider,
                                            const JINJA_CMETA_VALUE *value) {
  JINJA_CMETA_SCALAR scalar;
  JINJA_CMETA_STATUS status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, value, &scalar);
  char number[64];
  size_t size = 0u;

  if (status != JINJA_CMETA_OK) return status;
  switch (scalar.kind) {
  case JINJA_CMETA_SCALAR_NONE: return jinja_json_write(provider, "null", 4u);
  case JINJA_CMETA_SCALAR_BOOL:
    return jinja_json_write(provider, scalar.boolean ? "true" : "false", scalar.boolean ? 4u : 5u);
  case JINJA_CMETA_SCALAR_SINT:
    size = (size_t)snprintf(number, sizeof(number), "%lld", (long long)scalar.sint);
    break;
  case JINJA_CMETA_SCALAR_UINT:
    size = (size_t)snprintf(number, sizeof(number), "%llu", (unsigned long long)scalar.uint);
    break;
  case JINJA_CMETA_SCALAR_FLOAT:
    status = jinja_json_float_text(scalar.floating, number, &size);
    if (status != JINJA_CMETA_OK) return status;
    break;
  case JINJA_CMETA_SCALAR_STRING:
    return jinja_json_string(provider, vstr_from_buf((const char *)scalar.data, scalar.size));
  case JINJA_CMETA_SCALAR_UNDEFINED:
    return JINJA_CMETA_ERR_RENDER;
  }
  if (size >= sizeof(number)) return JINJA_CMETA_ERR_RENDER;
  return jinja_json_write(provider, number, size);
}

static JINJA_CMETA_STATUS jinja_json_key(JINJA_CMETA_PROVIDER *provider,
                                         const JINJA_CMETA_VALUE *key) {
  JINJA_CMETA_SCALAR scalar;
  JINJA_CMETA_STATUS status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, key, &scalar);
  char number[64];
  size_t size = 0u;

  if (status != JINJA_CMETA_OK) return status;
  switch (scalar.kind) {
  case JINJA_CMETA_SCALAR_STRING:
    return jinja_json_string(provider, vstr_from_buf((const char *)scalar.data, scalar.size));
  case JINJA_CMETA_SCALAR_NONE: return jinja_json_string(provider, vstr_from_cstr("null"));
  case JINJA_CMETA_SCALAR_BOOL:
    return jinja_json_string(provider, vstr_from_cstr(scalar.boolean ? "true" : "false"));
  case JINJA_CMETA_SCALAR_SINT:
    size = (size_t)snprintf(number, sizeof(number), "%lld", (long long)scalar.sint);
    break;
  case JINJA_CMETA_SCALAR_UINT:
    size = (size_t)snprintf(number, sizeof(number), "%llu", (unsigned long long)scalar.uint);
    break;
  case JINJA_CMETA_SCALAR_FLOAT:
    status = jinja_json_float_text(scalar.floating, number, &size);
    if (status != JINJA_CMETA_OK) return status;
    break;
  case JINJA_CMETA_SCALAR_UNDEFINED:
    return JINJA_CMETA_ERR_RENDER;
  }
  if (size >= sizeof(number)) return JINJA_CMETA_ERR_RENDER;
  return jinja_json_string(provider, vstr_from_buf(number, size));
}

static JINJA_CMETA_STATUS jinja_json_indent(JINJA_CMETA_PROVIDER *provider, size_t width,
                                            size_t depth) {
  static const char spaces[] = "                                ";
  size_t count;
  JINJA_CMETA_STATUS status = jinja_json_write(provider, "\n", 1u);
  if (status != JINJA_CMETA_OK) return status;
  if (width != 0u && depth > provider->shared.semantics.max_string_bytes / width)
    return JINJA_CMETA_ERR_CAPACITY;
  count = width * depth;
  while (count != 0u) {
    const size_t chunk = count < sizeof(spaces) - 1u ? count : sizeof(spaces) - 1u;
    status = jinja_json_write(provider, spaces, chunk);
    if (status != JINJA_CMETA_OK) return status;
    count -= chunk;
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_json_value(JINJA_CMETA_PROVIDER *provider,
                                           const JINJA_CMETA_VALUE *value, size_t depth,
                                           int pretty, size_t indent);

static JINJA_CMETA_STATUS jinja_json_array(JINJA_CMETA_PROVIDER *provider,
                                           const JINJA_CMETA_VALUE *values, size_t count,
                                           size_t depth, int pretty, size_t indent) {
  JINJA_CMETA_STATUS status;
  if (count != 0u && values == NULL) return JINJA_CMETA_ERR_RENDER;
  status = jinja_json_write(provider, "[", 1u);
  for (size_t i = 0u; status == JINJA_CMETA_OK && i < count; ++i) {
    if (pretty) status = jinja_json_indent(provider, indent, depth + 1u);
    if (status == JINJA_CMETA_OK)
      status = jinja_json_value(provider, &values[i], depth + 1u, pretty, indent);
    if (status == JINJA_CMETA_OK && i + 1u < count)
      status = jinja_json_write(provider, pretty ? "," : ", ", pretty ? 1u : 2u);
  }
  if (status == JINJA_CMETA_OK && pretty && count != 0u)
    status = jinja_json_indent(provider, indent, depth);
  if (status == JINJA_CMETA_OK) status = jinja_json_write(provider, "]", 1u);
  return status;
}

static JINJA_CMETA_STATUS jinja_json_range(JINJA_CMETA_PROVIDER *provider,
                                           const JINJA_CMETA_RANGE *range, size_t depth,
                                           int pretty, size_t indent) {
  JINJA_CMETA_STATUS status;
  if (range == NULL) return JINJA_CMETA_ERR_RENDER;
  status = jinja_json_write(provider, "[", 1u);
  for (uint64_t i = 0u; status == JINJA_CMETA_OK && i < range->count; ++i) {
    JINJA_CMETA_VALUE item = {.kind = JINJA_CMETA_VALUE_INTEGER,
                              .integer = jinja_range_item(range, i)};
    if (pretty) status = jinja_json_indent(provider, indent, depth + 1u);
    if (status == JINJA_CMETA_OK)
      status = jinja_json_value(provider, &item, depth + 1u, pretty, indent);
    if (status == JINJA_CMETA_OK && i + 1u < range->count)
      status = jinja_json_write(provider, pretty ? "," : ", ", pretty ? 1u : 2u);
  }
  if (status == JINJA_CMETA_OK && pretty && range->count != 0u)
    status = jinja_json_indent(provider, indent, depth);
  if (status == JINJA_CMETA_OK) status = jinja_json_write(provider, "]", 1u);
  return status;
}

static JINJA_CMETA_STATUS jinja_json_key_order(JINJA_CMETA_PROVIDER *provider,
                                               const JINJA_CMETA_VALUE *left,
                                               const JINJA_CMETA_VALUE *right, int *after) {
  JINJA_CMETA_SCALAR a = {0}, b = {0};
  JINJA_CMETA_STATUS status;
  size_t common;
  int compare;

  if (after == NULL) return JINJA_CMETA_ERR_RENDER;
  *after = 0;
  status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, left, &a);
  if (status == JINJA_CMETA_OK) status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, right, &b);
  if (status != JINJA_CMETA_OK) return status;
  if (a.kind != JINJA_CMETA_SCALAR_STRING || b.kind != JINJA_CMETA_SCALAR_STRING) return JINJA_CMETA_OK;
  if (vstr_utf8_invalid_offset(vstr_from_buf((const char *)a.data, a.size)) != SIZE_MAX ||
      vstr_utf8_invalid_offset(vstr_from_buf((const char *)b.data, b.size)) != SIZE_MAX)
    return JINJA_CMETA_ERR_METADATA;
  common = a.size < b.size ? a.size : b.size;
  compare = common == 0u ? 0 : memcmp(a.data, b.data, common);
  *after = compare > 0 || (compare == 0 && a.size > b.size);
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_json_dict(JINJA_CMETA_PROVIDER *provider,
                                          const JINJA_CMETA_VALUE *dict, size_t depth,
                                          int pretty, size_t indent) {
  JINJA_CMETA_JSON_ENTRY *entries;
  size_t count, used = 0u;
  JINJA_CMETA_STATUS status;

  if (dict == NULL || dict->kind != JINJA_CMETA_VALUE_DICT) return JINJA_CMETA_ERR_RENDER;
  status = jinja_dict_unique_count(&provider->shared.semantics, dict, depth, &count);
  if (status != JINJA_CMETA_OK) return status;
  entries = count == 0u ? NULL : (JINJA_CMETA_JSON_ENTRY *)jinja_provider_zero(provider, count,
      sizeof(*entries));
  if (count != 0u && entries == NULL) return provider->shared.status;
  for (size_t i = 0u; status == JINJA_CMETA_OK && i < dict->collection_item_count; ++i) {
    JINJA_CMETA_VALUE ignored;
    int first;
    status = jinja_dict_entry_is_first(&provider->shared.semantics, dict, i, depth, &first);
    if (status == JINJA_CMETA_OK && first) {
      int found = 0;
      status = jinja_dict_entry_value(&provider->shared.semantics, dict, i, depth, &entries[used].key, &ignored);
      if (status == JINJA_CMETA_OK)
        status = jinja_dict_lookup(&provider->shared.semantics, dict, &entries[used].key, depth, &entries[used].value, &found);
      if (status == JINJA_CMETA_OK && !found) status = JINJA_CMETA_ERR_RENDER;
      if (status == JINJA_CMETA_OK) ++used;
    }
  }
  if (status != JINJA_CMETA_OK) goto cleanup;
  if (used != count) {
    status = JINJA_CMETA_ERR_RENDER;
    goto cleanup;
  }
  for (size_t i = 1u; i < count; ++i) {
    size_t cursor = i;
    while (cursor != 0u) {
      int after;
      status = jinja_json_key_order(provider, &entries[cursor - 1u].key, &entries[cursor].key, &after);
      if (status != JINJA_CMETA_OK || !after) break;
      JINJA_CMETA_JSON_ENTRY swap = entries[cursor];
      entries[cursor] = entries[cursor - 1u];
      entries[cursor - 1u] = swap;
      --cursor;
    }
    if (status != JINJA_CMETA_OK) goto cleanup;
  }
  status = jinja_json_write(provider, "{", 1u);
  for (size_t i = 0u; status == JINJA_CMETA_OK && i < count; ++i) {
    if (pretty) status = jinja_json_indent(provider, indent, depth + 1u);
    if (status == JINJA_CMETA_OK) status = jinja_json_key(provider, &entries[i].key);
    if (status == JINJA_CMETA_OK) status = jinja_json_write(provider, ": ", 2u);
    if (status == JINJA_CMETA_OK)
      status = jinja_json_value(provider, &entries[i].value, depth + 1u, pretty, indent);
    if (status == JINJA_CMETA_OK && i + 1u < count)
      status = jinja_json_write(provider, pretty ? "," : ", ", pretty ? 1u : 2u);
  }
  if (status == JINJA_CMETA_OK && pretty && count != 0u)
    status = jinja_json_indent(provider, indent, depth);
  if (status == JINJA_CMETA_OK) status = jinja_json_write(provider, "}", 1u);
cleanup:
  jinja_cmeta_memory_drop(entries);
  return status;
}

static JINJA_CMETA_STATUS jinja_json_struct(JINJA_CMETA_PROVIDER *provider,
                                            JINJA_CMETA_BORROWED_VIEW node, size_t depth,
                                            int pretty, size_t indent) {
  cmeta_object_ref object = CMETA_OBJECT_REF_INIT;
  cmeta_cleanup cleanup = CMETA_CLEANUP_INIT;
  const cmeta_data_struct_shape *shape;
  JINJA_CMETA_STATUS status;
  cmeta_status object_status;

  if (node.object == NULL || !cmeta_data_desc_valid(node.desc) ||
      node.desc->kind != CMETA_DATA_STRUCT)
    return JINJA_CMETA_ERR_METADATA;
  shape = (const cmeta_data_struct_shape *)node.desc->shape;
  object_status = cmeta_object_borrow(&object, (void *)node.object, node.desc, NULL);
  if (object_status != CMETA_OK) return JINJA_CMETA_ERR_METADATA;
  object_status = cmeta_cleanup_object(&cleanup, &object);
  if (object_status != CMETA_OK) {
    cmeta_object_release(&object);
    return JINJA_CMETA_ERR_METADATA;
  }
  status = jinja_json_write(provider, "{", 1u);
  for (size_t i = 0u; status == JINJA_CMETA_OK && i < shape->field_count; ++i) {
    const cmeta_data_field_desc *field = cmeta_data_struct_field(shape, i);
    const cmeta_data_desc *child_desc = NULL;
    const void *child = NULL;
    int found = 0;
    JINJA_CMETA_VALUE child_value;
    if (field == NULL || field->name == NULL) {
      status = JINJA_CMETA_ERR_METADATA;
      break;
    }
    status = jinja_object_field_read(&provider->shared.field_name, provider->shared.memory, &object, vstr_from_cstr(field->name),
        &child_desc, &child, &found);
    if (status != JINJA_CMETA_OK) break;
    if (!found) {
      status = JINJA_CMETA_ERR_METADATA;
      break;
    }
    if (pretty) status = jinja_json_indent(provider, indent, depth + 1u);
    if (status == JINJA_CMETA_OK) status = jinja_json_string(provider, vstr_from_cstr(field->name));
    if (status == JINJA_CMETA_OK) status = jinja_json_write(provider, ": ", 2u);
    child_value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_BORROWED,
        .borrowed = {.object = child, .desc = child_desc}};
    if (status == JINJA_CMETA_OK)
      status = jinja_json_value(provider, &child_value, depth + 1u, pretty, indent);
    if (status == JINJA_CMETA_OK && i + 1u < shape->field_count)
      status = jinja_json_write(provider, pretty ? "," : ", ", pretty ? 1u : 2u);
  }
  if (status == JINJA_CMETA_OK && pretty && shape->field_count != 0u)
    status = jinja_json_indent(provider, indent, depth);
  if (status == JINJA_CMETA_OK) status = jinja_json_write(provider, "}", 1u);
  cmeta_cleanup_run(&cleanup);
  return status;
}

static JINJA_CMETA_STATUS jinja_json_value_impl(JINJA_CMETA_PROVIDER *provider,
                                                const JINJA_CMETA_VALUE *value, size_t depth,
                                                int pretty, size_t indent) {
  if (value->kind == JINJA_CMETA_VALUE_LIST || value->kind == JINJA_CMETA_VALUE_TUPLE)
    return jinja_json_array(provider, value->collection_values, value->collection_item_count,
                            depth, pretty, indent);
  if (value->kind == JINJA_CMETA_VALUE_RANGE)
    return jinja_json_range(provider, &value->range, depth, pretty, indent);
  if (value->kind == JINJA_CMETA_VALUE_DICT)
    return jinja_json_dict(provider, value, depth, pretty, indent);
  if (value->kind == JINJA_CMETA_VALUE_BORROWED) {
    const cmeta_data_desc *desc = value->borrowed.desc;
    if (value->borrowed.object == NULL || !cmeta_data_desc_valid(desc)) return JINJA_CMETA_ERR_METADATA;
    if (desc->kind == CMETA_DATA_STRUCT)
      return jinja_json_struct(provider, value->borrowed, depth, pretty, indent);
    if (desc->kind == CMETA_DATA_SEQUENCE || desc->kind == CMETA_DATA_SET) {
      JINJA_CMETA_VALUE source = *value;
      JINJA_CMETA_VALUE list;
      JINJA_CMETA_STATUS status = jinja_materialize_list(provider, &source, &list);
      if (status != JINJA_CMETA_OK) return status;
      return jinja_json_array(provider, list.collection_values, list.collection_item_count,
                              depth, pretty, indent);
    }
  }
  return jinja_json_scalar(provider, value);
}

static JINJA_CMETA_STATUS jinja_json_value(JINJA_CMETA_PROVIDER *provider,
                                           const JINJA_CMETA_VALUE *value, size_t depth,
                                           int pretty, size_t indent) {
  JINJA_CMETA_STATUS status = jinja_value_traversal_enter(&provider->shared.semantics);
  if (status != JINJA_CMETA_OK) return status;
  status = jinja_json_value_impl(provider, value, depth, pretty, indent);
  --provider->shared.semantics.value_depth;
  return status;
}

static JINJA_CMETA_STATUS jinja_tojson_value(JINJA_CMETA_PROVIDER *provider,
                                             JINJA_CMETA_VALUE *operand,
                                             const JINJA_CMETA_VALUE *indent_value,
                                             JINJA_CMETA_VALUE *result) {
  const size_t start = provider->shared.slice_byte_count;
  size_t indent = 0u;
  int pretty = 0;
  JINJA_CMETA_STATUS status;

  if (indent_value != NULL && indent_value->kind != JINJA_CMETA_VALUE_NONE) {
    int valid;
    int64_t requested;
    status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, indent_value, &requested, &valid);
    if (status != JINJA_CMETA_OK) return status;
    if (!valid || requested < 0) return JINJA_CMETA_ERR_RENDER;
    indent = (size_t)requested;
    pretty = 1;
  }
  status = jinja_json_value(provider, operand, 0u, pretty, indent);
  if (status != JINJA_CMETA_OK) return status;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING, .string_safe = 1,
      .string = vstr_from_buf(provider->shared.slice_bytes + start,
          provider->shared.slice_byte_count - start)};
  return JINJA_CMETA_OK;
}

typedef enum JINJA_CMETA_URLIZE_KIND {
  JINJA_CMETA_URLIZE_NONE,
  JINJA_CMETA_URLIZE_HTTP,
  JINJA_CMETA_URLIZE_WWW,
  JINJA_CMETA_URLIZE_MAILTO,
  JINJA_CMETA_URLIZE_EMAIL,
  JINJA_CMETA_URLIZE_EXTRA
} JINJA_CMETA_URLIZE_KIND;

static unsigned char jinja_urlize_lower(unsigned char value) {
  return value >= 'A' && value <= 'Z' ? (unsigned char)(value + ('a' - 'A')) : value;
}

static int jinja_urlize_starts(vstr value, const char *prefix) {
  size_t length = strlen(prefix);
  if (value.len < length) return 0;
  for (size_t i = 0u; i < length; ++i)
    if (jinja_urlize_lower((unsigned char)value.data[i]) != (unsigned char)prefix[i]) return 0;
  return 1;
}

static int jinja_urlize_host(vstr host) {
  size_t last_dot = SIZE_MAX;
  if (host.len == 0u) return 0;
  if (host.data[0] == '[' && host.len >= 4u && host.data[host.len - 1u] == ']') {
    for (size_t i = 1u; i + 1u < host.len; ++i) {
      unsigned char c = (unsigned char)host.data[i];
      if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
            (c >= 'A' && c <= 'F') || c == ':')) return 0;
    }
    return 1;
  }
  for (size_t i = 0u; i < host.len; ++i) {
    unsigned char c = (unsigned char)host.data[i];
    if (c == '.') {
      if (i == 0u || i + 1u == host.len || host.data[i - 1u] == '.' || host.data[i + 1u] == '.') return 0;
      last_dot = i;
    } else if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                 (c >= '0' && c <= '9') || c == '-' || c == '%')) return 0;
  }
  return last_dot != SIZE_MAX && host.len - last_dot >= 3u;
}

static int jinja_urlize_email(vstr value) {
  size_t at = SIZE_MAX;
  for (size_t i = 0u; i < value.len; ++i) {
    unsigned char c = (unsigned char)value.data[i];
    if (c == '@') {
      if (at != SIZE_MAX) return 0;
      at = i;
    } else if (c <= ' ' || c == ':' || c == '<' || c == '>' || c == '(' || c == ')') return 0;
  }
  return at != SIZE_MAX && at != 0u && at + 1u < value.len &&
      jinja_urlize_host(vstr_from_buf(value.data + at + 1u, value.len - at - 1u));
}

static int jinja_urlize_extra_scheme(vstr scheme) {
  size_t colon = 0u;
  if (scheme.len < 3u) return 0;
  while (colon < scheme.len && scheme.data[colon] != ':') {
    unsigned char c = (unsigned char)scheme.data[colon];
    if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
          c == '_' || c == '.' || c == '+' || c == '-')) return 0;
    ++colon;
  }
  return colon >= 2u && colon < scheme.len &&
      (colon + 1u == scheme.len ||
       (colon + 2u == scheme.len && scheme.data[colon + 1u] == '/') ||
       (colon + 3u == scheme.len && scheme.data[colon + 1u] == '/' && scheme.data[colon + 2u] == '/'));
}

static JINJA_CMETA_URLIZE_KIND jinja_urlize_kind(vstr word,
    const JINJA_CMETA_VALUE *extra_schemes, size_t extra_count) {
  size_t host_start = 0u;
  if (jinja_urlize_starts(word, "http://")) host_start = sizeof("http://") - 1u;
  else if (jinja_urlize_starts(word, "https://")) host_start = sizeof("https://") - 1u;
  if (host_start != 0u) {
    size_t host_end = host_start;
    while (host_end < word.len && word.data[host_end] != ':' && word.data[host_end] != '/' &&
           word.data[host_end] != '?' && word.data[host_end] != '#') ++host_end;
    if (jinja_urlize_host(vstr_from_buf(word.data + host_start, host_end - host_start)))
      return JINJA_CMETA_URLIZE_HTTP;
  }
  if (jinja_urlize_starts(word, "www.")) {
    size_t host_end = 0u;
    while (host_end < word.len && word.data[host_end] != '/' && word.data[host_end] != '?' &&
           word.data[host_end] != '#') ++host_end;
    if (jinja_urlize_host(vstr_from_buf(word.data, host_end))) return JINJA_CMETA_URLIZE_WWW;
  }
  if (jinja_urlize_starts(word, "mailto:") && word.len > sizeof("mailto:") - 1u &&
      jinja_urlize_email(vstr_from_buf(word.data + sizeof("mailto:") - 1u,
          word.len - (sizeof("mailto:") - 1u))))
    return JINJA_CMETA_URLIZE_MAILTO;
  if (word.len != 0u && word.data[0] != '@' && !jinja_urlize_starts(word, "www.") &&
      jinja_urlize_email(word)) return JINJA_CMETA_URLIZE_EMAIL;
  for (size_t i = 0u; i < extra_count; ++i) {
    vstr scheme = extra_schemes[i].string;
    if (word.len > scheme.len && memcmp(word.data, scheme.data, scheme.len) == 0)
      return JINJA_CMETA_URLIZE_EXTRA;
  }
  return JINJA_CMETA_URLIZE_NONE;
}

static JINJA_CMETA_STATUS jinja_urlize_write_text(JINJA_CMETA_PROVIDER *provider,
    vstr text, int safe) {
  if (text.len == 0u) return JINJA_CMETA_OK;
  const int written = safe ? jinja_concat_write(text.data, text.len, provider)
      : jinja_html_write(text.data, text.len, jinja_concat_write, provider);
  return written == 0 ? JINJA_CMETA_OK : provider->shared.status;
}

static JINJA_CMETA_STATUS jinja_urlize_trim(vstr input, int has_limit, int64_t limit,
    vstr *display, int *ellipsis) {
  size_t count = 0u;
  size_t cursor = 0u;
  if (display == NULL || ellipsis == NULL) return JINJA_CMETA_ERR_RENDER;
  while (cursor < input.len) {
    unicode_scalar scalar;
    if (unicode_utf8_next(input, &cursor, &scalar) != SALTS_UNICODE_OK)
      return JINJA_CMETA_ERR_METADATA;
    ++count;
  }
  *display = input;
  *ellipsis = 0;
  if (!has_limit || (limit >= 0 && count <= (uint64_t)limit)) return JINJA_CMETA_OK;
  size_t retain;
  if (limit >= 0) retain = (size_t)limit;
  else {
    uint64_t magnitude = UINT64_C(0) - (uint64_t)limit;
    retain = magnitude >= count ? 0u : count - (size_t)magnitude;
  }
  cursor = 0u;
  for (size_t i = 0u; i < retain; ++i) {
    unicode_scalar scalar;
    if (unicode_utf8_next(input, &cursor, &scalar) != SALTS_UNICODE_OK)
      return JINJA_CMETA_ERR_METADATA;
  }
  *display = vstr_from_buf(input.data, cursor);
  *ellipsis = 1;
  return JINJA_CMETA_OK;
}

static int jinja_urlize_rel_has_nofollow(vstr rel) {
  size_t cursor = 0u;
  while (cursor < rel.len) {
    while (cursor < rel.len && (unsigned char)rel.data[cursor] <= ' ') ++cursor;
    size_t start = cursor;
    while (cursor < rel.len && (unsigned char)rel.data[cursor] > ' ') ++cursor;
    if (cursor - start == sizeof("nofollow") - 1u &&
        memcmp(rel.data + start, "nofollow", sizeof("nofollow") - 1u) == 0) return 1;
  }
  return 0;
}

static JINJA_CMETA_STATUS jinja_urlize_link(JINJA_CMETA_PROVIDER *provider,
    vstr word, JINJA_CMETA_URLIZE_KIND kind, int input_safe, int has_limit, int64_t limit,
    int nofollow, const JINJA_CMETA_VALUE *target, const JINJA_CMETA_VALUE *rel) {
  const size_t mailto_size = sizeof("mailto:") - 1u;
  vstr display = word;
  int ellipsis = 0;
  JINJA_CMETA_STATUS status;
  if (kind == JINJA_CMETA_URLIZE_MAILTO) display = vstr_from_buf(word.data + mailto_size, word.len - mailto_size);
  status = jinja_urlize_trim(display, has_limit, limit, &display, &ellipsis);
  if (status != JINJA_CMETA_OK) return status;
  if (jinja_concat_write("<a href=\"", 9u, provider) != 0) return provider->shared.status;
  if (kind == JINJA_CMETA_URLIZE_WWW && jinja_concat_write("https://", 8u, provider) != 0)
    return provider->shared.status;
  if (kind == JINJA_CMETA_URLIZE_EMAIL && jinja_concat_write("mailto:", mailto_size, provider) != 0)
    return provider->shared.status;
  if (jinja_html_write(word.data, word.len, jinja_concat_write, provider) != 0) return provider->shared.status;
  if (jinja_concat_write("\"", 1u, provider) != 0) return provider->shared.status;
  if (kind != JINJA_CMETA_URLIZE_MAILTO && kind != JINJA_CMETA_URLIZE_EMAIL &&
      (nofollow || (rel != NULL && rel->string.len != 0u))) {
    const int has_nofollow = rel != NULL && jinja_urlize_rel_has_nofollow(rel->string);
    if (jinja_concat_write(" rel=\"", 6u, provider) != 0) return provider->shared.status;
    if (nofollow && !has_nofollow && jinja_concat_write("nofollow", 8u, provider) != 0)
      return provider->shared.status;
    if (rel != NULL && rel->string.len != 0u) {
      if (nofollow && !has_nofollow && jinja_concat_write(" ", 1u, provider) != 0)
        return provider->shared.status;
      if (jinja_html_write(rel->string.data, rel->string.len, jinja_concat_write, provider) != 0)
        return provider->shared.status;
    }
    if (jinja_concat_write("\"", 1u, provider) != 0) return provider->shared.status;
  }
  if (kind != JINJA_CMETA_URLIZE_MAILTO && kind != JINJA_CMETA_URLIZE_EMAIL &&
      target != NULL && target->string.len != 0u) {
    if (jinja_concat_write(" target=\"", 9u, provider) != 0 ||
        jinja_html_write(target->string.data, target->string.len, jinja_concat_write, provider) != 0 ||
        jinja_concat_write("\"", 1u, provider) != 0)
      return provider->shared.status;
  }
  if (jinja_concat_write(">", 1u, provider) != 0) return provider->shared.status;
  status = jinja_urlize_write_text(provider, display, input_safe);
  if (status != JINJA_CMETA_OK) return status;
  if (ellipsis && jinja_concat_write("...", 3u, provider) != 0) return provider->shared.status;
  if (jinja_concat_write("</a>", 4u, provider) != 0) return provider->shared.status;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_urlize_word(JINJA_CMETA_PROVIDER *provider,
    vstr word, int input_safe, int has_limit, int64_t limit, int nofollow,
    const JINJA_CMETA_VALUE *target, const JINJA_CMETA_VALUE *rel,
    const JINJA_CMETA_VALUE *extra_schemes, size_t extra_count) {
  size_t begin = 0u;
  size_t end = word.len;
  while (begin < end && (word.data[begin] == '(' || word.data[begin] == '<')) ++begin;
  while (end > begin && (word.data[end - 1u] == ')' || word.data[end - 1u] == '>' ||
                         word.data[end - 1u] == '.' || word.data[end - 1u] == ',')) --end;
  for (size_t pair = 0u; pair < 2u; ++pair) {
    const char opening = pair == 0u ? '(' : '<';
    const char closing = pair == 0u ? ')' : '>';
    size_t opening_count = 0u;
    size_t closing_count = 0u;
    for (size_t i = begin; i < end; ++i) {
      opening_count += word.data[i] == opening;
      closing_count += word.data[i] == closing;
    }
    while (opening_count > closing_count && end < word.len && word.data[end] == closing) {
      ++end;
      ++closing_count;
    }
  }
  JINJA_CMETA_STATUS status = jinja_urlize_write_text(provider,
      vstr_from_buf(word.data, begin), input_safe);
  if (status != JINJA_CMETA_OK) return status;
  const vstr middle = vstr_from_buf(word.data + begin, end - begin);
  const JINJA_CMETA_URLIZE_KIND kind = jinja_urlize_kind(middle, extra_schemes, extra_count);
  status = kind == JINJA_CMETA_URLIZE_NONE
      ? jinja_urlize_write_text(provider, middle, input_safe)
      : jinja_urlize_link(provider, middle, kind, input_safe, has_limit, limit, nofollow, target, rel);
  if (status != JINJA_CMETA_OK) return status;
  return jinja_urlize_write_text(provider, vstr_from_buf(word.data + end, word.len - end), input_safe);
}

static JINJA_CMETA_STATUS jinja_urlize_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, const JINJA_CMETA_VALUE *trim_value,
    const JINJA_CMETA_VALUE *nofollow_value, const JINJA_CMETA_VALUE *target_value,
    const JINJA_CMETA_VALUE *rel_value, const JINJA_CMETA_VALUE *extra_value,
    JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_VALUE string, target = {0}, rel = {0};
  JINJA_CMETA_VALUE extras = {.kind = JINJA_CMETA_VALUE_LIST};
  int has_limit = 0;
  int64_t limit = 0;
  int nofollow = 0;
  JINJA_CMETA_STATUS status = jinja_string_value(provider, operand, &string);
  if (status != JINJA_CMETA_OK) return status;
  if (vstr_utf8_invalid_offset(string.string) != SIZE_MAX) return JINJA_CMETA_ERR_METADATA;
  if (trim_value != NULL && trim_value->kind != JINJA_CMETA_VALUE_NONE) {
    int valid;
    status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, trim_value, &limit, &valid);
    if (status != JINJA_CMETA_OK || !valid) return status != JINJA_CMETA_OK ? status : JINJA_CMETA_ERR_RENDER;
    has_limit = 1;
  }
  if (nofollow_value != NULL) {
    status = jinja_value_truthy(provider, nofollow_value, &nofollow);
    if (status != JINJA_CMETA_OK) return status;
  }
  if (target_value != NULL && target_value->kind != JINJA_CMETA_VALUE_NONE) {
    target = *target_value;
    status = jinja_string_value(provider, &target, &target);
    if (status != JINJA_CMETA_OK || vstr_utf8_invalid_offset(target.string) != SIZE_MAX)
      return status != JINJA_CMETA_OK ? status : JINJA_CMETA_ERR_METADATA;
  }
  if (rel_value != NULL && rel_value->kind != JINJA_CMETA_VALUE_NONE) {
    rel = *rel_value;
    status = jinja_string_value(provider, &rel, &rel);
    if (status != JINJA_CMETA_OK || vstr_utf8_invalid_offset(rel.string) != SIZE_MAX)
      return status != JINJA_CMETA_OK ? status : JINJA_CMETA_ERR_METADATA;
  }
  if (extra_value != NULL && extra_value->kind != JINJA_CMETA_VALUE_NONE) {
    JINJA_CMETA_VALUE source = *extra_value;
    status = jinja_materialize_list(provider, &source, &extras);
    if (status != JINJA_CMETA_OK) return status;
    for (size_t i = 0u; i < extras.collection_item_count; ++i) {
      if (!jinja_value_is_string(&extras.collection_values[i]) ||
          vstr_utf8_invalid_offset(extras.collection_values[i].string) != SIZE_MAX ||
          !jinja_urlize_extra_scheme(extras.collection_values[i].string))
        return JINJA_CMETA_ERR_RENDER;
    }
  }
  const size_t start = provider->shared.slice_byte_count;
  size_t cursor = 0u;
  while (cursor < string.string.len) {
    const size_t begin = cursor;
    unicode_scalar scalar;
    if (unicode_utf8_next(string.string, &cursor, &scalar) != SALTS_UNICODE_OK)
      return JINJA_CMETA_ERR_METADATA;
    const int space = jinja_striptags_space(scalar);
    while (cursor < string.string.len) {
      const size_t next = cursor;
      if (unicode_utf8_next(string.string, &cursor, &scalar) != SALTS_UNICODE_OK)
        return JINJA_CMETA_ERR_METADATA;
      if (jinja_striptags_space(scalar) != space) {
        cursor = next;
        break;
      }
    }
    const vstr part = vstr_from_buf(string.string.data + begin, cursor - begin);
    status = space ? jinja_urlize_write_text(provider, part, string.string_safe)
        : jinja_urlize_word(provider, part, string.string_safe, has_limit, limit, nofollow,
            target_value != NULL && target_value->kind != JINJA_CMETA_VALUE_NONE ? &target : NULL,
            rel_value != NULL && rel_value->kind != JINJA_CMETA_VALUE_NONE ? &rel : NULL,
            extras.collection_values, extras.collection_item_count);
    if (status != JINJA_CMETA_OK) return status;
  }
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
      .string_safe = provider->autoescape,
      .string = vstr_from_buf(provider->shared.slice_bytes + start,
          provider->shared.slice_byte_count - start)};
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_attr_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, const JINJA_CMETA_VALUE *name, JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_SCALAR scalar = {0};
  JINJA_CMETA_VALUE key;
  JINJA_CMETA_STATUS status;
  if (!jinja_value_is_string(name)) return JINJA_CMETA_ERR_RENDER;
  status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, name, &scalar);
  if (status != JINJA_CMETA_OK) return status;
  if (scalar.size > provider->shared.semantics.max_string_bytes) return JINJA_CMETA_ERR_CAPACITY;
  key = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
      .string = vstr_from_buf((const char *)scalar.data, scalar.size)};
  if (vstr_utf8_invalid_offset(key.string) != SIZE_MAX) return JINJA_CMETA_ERR_METADATA;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
  if (operand->kind == JINJA_CMETA_VALUE_UNDEFINED) return JINJA_CMETA_ERR_RENDER;
  if (operand->kind == JINJA_CMETA_VALUE_LOOP ||
      operand->kind == JINJA_CMETA_VALUE_NAMESPACE || operand->kind == JINJA_CMETA_VALUE_RANGE ||
      operand->kind == JINJA_CMETA_VALUE_CYCLER || operand->kind == JINJA_CMETA_VALUE_JOINER ||
      (operand->kind == JINJA_CMETA_VALUE_TUPLE && operand->identity.source == &jinja_groupby_identity) ||
      (operand->kind == JINJA_CMETA_VALUE_CALLABLE && (operand->callable.kind == JINJA_CMETA_EXPRESSION_MACRO ||
          operand->callable.kind == JINJA_CMETA_EXPRESSION_BLOCK)))
    return jinja_lookup_item(provider, operand, &key, 0u, result);
  if (operand->kind == JINJA_CMETA_VALUE_BORROWED) {
    if (operand->borrowed.object == NULL || !cmeta_data_desc_valid(operand->borrowed.desc))
      return JINJA_CMETA_ERR_METADATA;
    if (operand->borrowed.desc->kind == CMETA_DATA_STRUCT)
      return jinja_lookup_struct_item(provider, operand->borrowed, key.string, result);
  }
  return JINJA_CMETA_OK;
}

/* Runtime filter arguments share compiled string constants in the reference
 * backend. Keep that provenance check local: constant-folded sameas expressions
 * are evaluated before that sharing. O(expression_count + string bytes), O(1). */
static int jinja_replace_same_string(const JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *left, const JINJA_CMETA_VALUE *right) {
  if (!vstr_eq(left->string, right->string)) return 0;
  if (left->string.len == 0u) return 1;
  /* Converting Markup arguments to plain str creates independent objects. */
  if (left->string_safe || right->string_safe) return 0;
  if (jinja_identity_equal(&left->identity, &right->identity)) return 1;
  if (left->identity.source == NULL || right->identity.source == NULL ||
      left->identity.type != NULL || right->identity.type != NULL) return 0;
  int left_constant = 0, right_constant = 0;
  for (size_t i = 0u; i < provider->instance->templ->expression_count; ++i) {
    const JINJA_CMETA_EXPRESSION_NODE *expression = &provider->instance->templ->expressions[i];
    if (expression->kind != JINJA_CMETA_EXPRESSION_STRING) continue;
    if (left->identity.source == expression) left_constant = 1;
    if (right->identity.source == expression) right_constant = 1;
    if (left_constant && right_constant) return 1;
  }
  return 0;
}

static JINJA_CMETA_STATUS jinja_replace_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, JINJA_CMETA_VALUE *old, JINJA_CMETA_VALUE *replacement,
    const JINJA_CMETA_VALUE *count, JINJA_CMETA_VALUE *result) {
  enum { INPUT = 0, OLD = 1, NEW = 2, STRING_COUNT = 3 };
  JINJA_CMETA_VALUE *inputs[STRING_COUNT] = {operand, old, replacement};
  JINJA_CMETA_VALUE strings[STRING_COUNT];
  JINJA_CMETA_STATUS status;
  int64_t limit = -1;
  int valid;
  for (size_t i = 0u; i < STRING_COUNT; ++i) {
    status = jinja_string_value(provider, inputs[i], &strings[i]);
    if (status != JINJA_CMETA_OK) return status;
    if (strings[i].string.len > provider->shared.semantics.max_string_bytes) return JINJA_CMETA_ERR_CAPACITY;
    if (vstr_utf8_invalid_offset(strings[i].string) != SIZE_MAX) return JINJA_CMETA_ERR_METADATA;
  }
  const int input_was_safe = strings[INPUT].string_safe;
  if (!provider->autoescape) strings[INPUT].string_safe = 0;
  else {
    if (strings[OLD].string_safe || (strings[NEW].string_safe && !strings[INPUT].string_safe)) {
      status = jinja_safety_value(provider, &strings[INPUT], JINJA_CMETA_EXPRESSION_ESCAPE, &strings[INPUT]);
      if (status != JINJA_CMETA_OK) return status;
    }
    /* Markup.replace escapes only the replacement; old remains the literal search key. */
    if (strings[INPUT].string_safe) {
      status = jinja_safety_value(provider, &strings[NEW], JINJA_CMETA_EXPRESSION_ESCAPE, &strings[NEW]);
      if (status != JINJA_CMETA_OK) return status;
    }
  }
  if (count != NULL && count->kind != JINJA_CMETA_VALUE_NONE) {
    status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, count, &limit, &valid);
    if (status != JINJA_CMETA_OK) return status;
    if (!valid) return JINJA_CMETA_ERR_RENDER;
  }
  /* Both str(Markup) and Markup.replace create an object, even for a no-op. */
  if (input_was_safe || strings[INPUT].string_safe)
    strings[INPUT].identity = (JINJA_CMETA_IDENTITY){0};
  if (limit == 0 || jinja_replace_same_string(provider, &strings[OLD], &strings[NEW])) {
    *result = strings[INPUT];
    return JINJA_CMETA_OK;
  }
  const vstr source = strings[INPUT].string;
  const vstr needle = strings[OLD].string;
  const vstr insert = strings[NEW].string;
  const size_t start = provider->shared.slice_byte_count;
  size_t cursor = 0u;
  /* Nonempty matches consume their full byte span and never overlap. Empty matches
     advance by UTF-8 scalar, including one final boundary. O(N*M + output bytes)
     worst case for substring search, O(1) scratch; all bytes share the render cap. */
  while (limit != 0) {
    size_t match = cursor;
    if (needle.len != 0u) {
      if (cursor == source.len) break;
      size_t found = vstr_find(vstr_from_buf(source.data + cursor, source.len - cursor), needle);
      if (found == SIZE_MAX) break;
      match += found;
    }
    if (match != cursor && jinja_concat_write(source.data + cursor, match - cursor, provider) != 0)
      return provider->shared.status;
    if (jinja_concat_write(insert.data, insert.len, provider) != 0) return provider->shared.status;
    if (limit > 0) --limit;
    cursor = match + needle.len;
    if (needle.len == 0u) {
      if (cursor == source.len) break;
      unicode_scalar scalar;
      if (unicode_utf8_next(source, &cursor, &scalar) != SALTS_UNICODE_OK)
        return JINJA_CMETA_ERR_METADATA;
      if (jinja_concat_write(source.data + scalar.byte_offset, scalar.byte_length, provider) != 0)
        return provider->shared.status;
    }
  }
  if (cursor == 0u && needle.len != 0u) {
    *result = strings[INPUT];
    return JINJA_CMETA_OK;
  }
  if (cursor < source.len && jinja_concat_write(source.data + cursor, source.len - cursor, provider) != 0)
    return provider->shared.status;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
      .string_safe = strings[INPUT].string_safe,
      .string = provider->shared.slice_byte_count == start ? vstr_from_cstr("")
          : vstr_from_buf(provider->shared.slice_bytes + start, provider->shared.slice_byte_count - start)};
  return JINJA_CMETA_OK;
}

/* The temporary ASCII spelling belongs to this conversion, not the render's
 * retained string arena. Unicode decimal digits shrink to one byte each. */
typedef struct JINJA_CMETA_NUMERIC_TEXT {
  char *data;
  size_t len;
} JINJA_CMETA_NUMERIC_TEXT;

static JINJA_CMETA_STATUS jinja_numeric_text(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_SCALAR *scalar, JINJA_CMETA_NUMERIC_TEXT *text) {
  vstr trimmed;
  *text = (JINJA_CMETA_NUMERIC_TEXT){0};
  if (!jinja_cmeta_string_append_fits(0u, scalar->size, provider->shared.semantics.max_string_bytes))
    return JINJA_CMETA_ERR_CAPACITY;
  if (unicode_trim_whitespace(vstr_from_buf((const char *)scalar->data, scalar->size),
                                   &trimmed) != SALTS_UNICODE_OK)
    return JINJA_CMETA_ERR_METADATA;
  char *buffer = (char *)jinja_provider_allocate(provider, trimmed.len + 1u, sizeof(char));
  if (buffer == NULL) return provider->shared.status;
  size_t cursor = 0u, length = 0u;
  unicode_scalar character;
  while (unicode_utf8_next(trimmed, &cursor, &character) == SALTS_UNICODE_OK) {
    uint32_t digit;
    if (character.value < 128u) {
      char c = (char)character.value;
      buffer[length++] = c >= 'A' && c <= 'Z' ? (char)(c + ('a' - 'A')) : c;
    } else if (unicode_decimal_value(character.value, &digit) == SALTS_UNICODE_OK) {
      buffer[length++] = (char)('0' + digit);
    } else {
      jinja_cmeta_memory_drop(buffer);
      return JINJA_CMETA_OK;
    }
  }
  /* trim_whitespace already validated the immutable UTF-8 input. */
  /* The admitted buffer has room for the shortened spelling and its NUL. */
  buffer[length] = '\0';
  *text = (JINJA_CMETA_NUMERIC_TEXT){.data = buffer, .len = length};
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_integer_text(const char *text, size_t size, int64_t base,
    int64_t *result, int *valid) {
  enum { BINARY_BASE = 2, OCTAL_BASE = 8, HEX_BASE = 16, MAX_BASE = 36 };
  *valid = 0;
  if (size == 0u || (base != 0 && (base < BINARY_BASE || base > MAX_BASE))) return JINJA_CMETA_OK;
  size_t cursor = text[0] == '-' || text[0] == '+' ? 1u : 0u;
  const int negative = text[0] == '-';
  int leading_zero = base == 0 && cursor < size && text[cursor] == '0';
  if (cursor + 1u < size && text[cursor] == '0') {
    char prefix = text[cursor + 1u];
    int prefix_base = prefix == 'b' ? BINARY_BASE : prefix == 'o' ? OCTAL_BASE :
        prefix == 'x' ? HEX_BASE : 0;
    if (prefix_base != 0 && (base == 0 || base == prefix_base)) {
      base = prefix_base;
      leading_zero = 0;
      cursor += 2u;
      if (cursor < size && text[cursor] == '_') ++cursor;
    }
  }
  if (base == 0) base = JINJA_CMETA_DECIMAL_RADIX;
  uint64_t magnitude = 0u;
  const uint64_t limit = (uint64_t)INT64_MAX + (negative ? 1u : 0u);
  int previous_digit = 0, nonzero = 0, overflow = 0;
  for (; cursor < size; ++cursor) {
    char c = text[cursor];
    if (c == '_' && previous_digit) { previous_digit = 0; continue; }
    int digit = c >= '0' && c <= '9' ? c - '0' :
        c >= 'a' && c <= 'z' ? c - 'a' + JINJA_CMETA_DECIMAL_RADIX : MAX_BASE;
    if (digit >= base) return JINJA_CMETA_OK;
    previous_digit = 1;
    nonzero |= digit != 0;
    if (magnitude > (limit - (unsigned)digit) / (unsigned)base) overflow = 1;
    if (!overflow) magnitude = magnitude * (unsigned)base + (unsigned)digit;
  }
  if (!previous_digit || (leading_zero && nonzero)) return JINJA_CMETA_OK;
  if (overflow) return JINJA_CMETA_ERR_CAPACITY;
  *result = negative ? -(int64_t)(magnitude - (magnitude != 0u)) - (magnitude != 0u)
                     : (int64_t)magnitude;
  *valid = 1;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_float_to_integer(double number, JINJA_CMETA_VALUE *result) {
  if (!isfinite(number)) return JINJA_CMETA_ERR_RENDER;
  if (number < (double)INT64_MIN || number >= -(double)INT64_MIN)
    return JINJA_CMETA_ERR_CAPACITY;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_INTEGER, .integer = (int64_t)number};
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_convert_number(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, JINJA_CMETA_EXPRESSION_KIND kind,
    const JINJA_CMETA_VALUE *default_value, const JINJA_CMETA_VALUE *base_value,
    JINJA_CMETA_VALUE *result) {
  const int integer = kind == JINJA_CMETA_EXPRESSION_TO_INT;
  *result = default_value != NULL ? *default_value : (JINJA_CMETA_VALUE){
      .kind = integer ? JINJA_CMETA_VALUE_INTEGER : JINJA_CMETA_VALUE_FLOAT};
  JINJA_CMETA_SCALAR scalar;
  JINJA_CMETA_STATUS status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, operand, &scalar);
  /* Containers and other nonnumeric objects use the filter's default. */
  if (status == JINJA_CMETA_ERR_RENDER) return JINJA_CMETA_OK;
  if (status != JINJA_CMETA_OK) return status;
  if (scalar.kind == JINJA_CMETA_SCALAR_UNDEFINED) return JINJA_CMETA_ERR_RENDER;
  if (scalar.kind == JINJA_CMETA_SCALAR_NONE) return JINJA_CMETA_OK;
  double number;
  if (scalar.kind == JINJA_CMETA_SCALAR_STRING) {
    JINJA_CMETA_NUMERIC_TEXT text;
    status = jinja_numeric_text(provider, &scalar, &text);
    if (status != JINJA_CMETA_OK || text.data == NULL) return status;
    if (integer) {
      int64_t base = JINJA_CMETA_DECIMAL_RADIX, converted = 0;
      int valid = 1;
      if (base_value != NULL)
        status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, base_value, &base, &valid);
      if (status == JINJA_CMETA_OK)
        status = jinja_integer_text(text.data, text.len, valid ? base : -1, &converted, &valid);
      if (status != JINJA_CMETA_OK || valid) {
        jinja_cmeta_memory_drop(text.data);
        if (status == JINJA_CMETA_OK)
          *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_INTEGER, .integer = converted};
        return status;
      }
    }
    /* Jinja int("42.23") explicitly converts decimal text through float. */
    int converted = jinja_float_parse_text(text.data, text.len, &number);
    jinja_cmeta_memory_drop(text.data);
    if (!converted || (integer && !isfinite(number))) return JINJA_CMETA_OK;
  } else if (scalar.kind == JINJA_CMETA_SCALAR_FLOAT) {
    number = scalar.floating;
    if (integer && isnan(number)) return JINJA_CMETA_OK;
  } else {
    int64_t integral = scalar.kind == JINJA_CMETA_SCALAR_BOOL ? scalar.boolean != 0 :
        scalar.kind == JINJA_CMETA_SCALAR_SINT ? scalar.sint : 0;
    if (integer) {
      if (scalar.kind == JINJA_CMETA_SCALAR_UINT) {
        if (scalar.uint > (uint64_t)INT64_MAX) return JINJA_CMETA_ERR_CAPACITY;
        integral = (int64_t)scalar.uint;
      }
      *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_INTEGER, .integer = integral};
      return JINJA_CMETA_OK;
    }
    number = scalar.kind == JINJA_CMETA_SCALAR_UINT ? (double)scalar.uint : (double)integral;
  }
  if (integer) return jinja_float_to_integer(number, result);
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_FLOAT, .floating = number};
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_round_integer(int64_t number, int64_t precision,
    JINJA_CMETA_VALUE *result) {
  enum { INT64_DECIMAL_DIGITS = 19 };
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_INTEGER, .integer = number};
  if (precision >= 0) return JINJA_CMETA_OK;
  if (precision < -INT64_DECIMAL_DIGITS) { result->integer = 0; return JINJA_CMETA_OK; }
  uint64_t scale = 1u;
  for (int64_t i = 0; i > precision; --i) scale *= JINJA_CMETA_DECIMAL_RADIX;
  const uint64_t magnitude = jinja_integer_magnitude(number);
  uint64_t quotient = magnitude / scale, remainder = magnitude % scale;
  if (remainder > scale / 2u || (remainder == scale / 2u && quotient % 2u != 0u)) ++quotient;
  const uint64_t limit = (uint64_t)INT64_MAX + (number < 0 ? 1u : 0u);
  if (quotient > limit / scale) return JINJA_CMETA_ERR_CAPACITY;
  uint64_t rounded = quotient * scale;
  result->integer = number < 0 ? -(int64_t)(rounded - (rounded != 0u)) - (rounded != 0u)
                               : (int64_t)rounded;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_round_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, const JINJA_CMETA_VALUE *precision_value,
    const JINJA_CMETA_VALUE *method_value, JINJA_CMETA_VALUE *result) {
  enum { COMMON, CEILING, FLOOR } method = COMMON;
  if (method_value != NULL) {
    JINJA_CMETA_SCALAR scalar;
    JINJA_CMETA_STATUS status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, method_value, &scalar);
    if (status != JINJA_CMETA_OK) return status;
    if (scalar.kind != JINJA_CMETA_SCALAR_STRING) return JINJA_CMETA_ERR_RENDER;
    const char *name = (const char *)scalar.data;
    if (jinja_name_equal(name, scalar.size, "ceil")) method = CEILING;
    else if (jinja_name_equal(name, scalar.size, "floor")) method = FLOOR;
    else if (!jinja_name_equal(name, scalar.size, "common")) return JINJA_CMETA_ERR_RENDER;
  }
  JINJA_CMETA_NUMBER number;
  JINJA_CMETA_STATUS status = jinja_number_from_value(provider->shared.semantics.max_string_bytes, operand, &number);
  if (status != JINJA_CMETA_OK) return status;
  JINJA_CMETA_VALUE precision = precision_value != NULL ? *precision_value :
      (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_INTEGER};
  const double input = number.kind == JINJA_CMETA_NUMBER_INTEGER ? (double)number.integer : number.floating;
  double rounded;
  if (method == COMMON) {
    int64_t places = 0;
    if (precision.kind != JINJA_CMETA_VALUE_NONE) {
      int valid;
      status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, &precision, &places, &valid);
      if (status != JINJA_CMETA_OK) return status;
      if (!valid) return JINJA_CMETA_ERR_RENDER;
    }
    if (number.kind == JINJA_CMETA_NUMBER_INTEGER)
      return jinja_round_integer(number.integer, places, result);
    if (!jinja_float_round(input, places, &rounded)) return JINJA_CMETA_ERR_RENDER;
    if (precision.kind == JINJA_CMETA_VALUE_NONE) return jinja_float_to_integer(rounded, result);
  } else {
    JINJA_CMETA_NUMBER places;
    status = jinja_number_from_value(provider->shared.semantics.max_string_bytes, &precision, &places);
    if (status != JINJA_CMETA_OK) return status;
    if (number.kind == JINJA_CMETA_NUMBER_INTEGER && places.kind == JINJA_CMETA_NUMBER_INTEGER &&
        places.integer >= 0) rounded = input;
    else {
      double scale = pow((double)JINJA_CMETA_DECIMAL_RADIX,
          places.kind == JINJA_CMETA_NUMBER_INTEGER ? (double)places.integer : places.floating);
      double scaled = input * scale;
      if (scale == 0.0 || !isfinite(scale) || !isfinite(scaled)) return JINJA_CMETA_ERR_RENDER;
      double integral = method == CEILING ? ceil(scaled) : floor(scaled);
      rounded = integral == 0.0 ? 0.0 : integral / scale;
    }
  }
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_FLOAT, .floating = rounded};
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_filesize_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, const JINJA_CMETA_VALUE *binary_value, JINJA_CMETA_VALUE *result) {
  enum { DECIMAL_BASE = 1000, BINARY_BASE = 1024, FRACTION_DIGITS = 1 };
  static const struct { const char *decimal, *binary; double limit; int rounded_down; } prefixes[] = {
      {"kB", "KiB", 1e6, 0}, {"MB", "MiB", 1e9, 0}, {"GB", "GiB", 1e12, 0}, {"TB", "TiB", 1e15, 0},
      {"PB", "PiB", 1e18, 0}, {"EB", "EiB", 1e21, 0}, {"ZB", "ZiB", 1e24, 1}, {"YB", "YiB", 1e27, 0}};
  const JINJA_CMETA_VALUE invalid = {.kind = JINJA_CMETA_VALUE_NONE};
  JINJA_CMETA_VALUE converted;
  JINJA_CMETA_STATUS status = jinja_convert_number(provider, operand,
      JINJA_CMETA_EXPRESSION_TO_FLOAT, &invalid, NULL, &converted);
  if (status != JINJA_CMETA_OK) return status;
  if (converted.kind != JINJA_CMETA_VALUE_FLOAT) return JINJA_CMETA_ERR_RENDER;
  int binary = 0;
  if (binary_value != NULL) {
    status = jinja_value_truthy(provider, binary_value, &binary);
    if (status != JINJA_CMETA_OK) return status;
  }
  const double bytes = converted.floating;
  const double base = binary ? BINARY_BASE : DECIMAL_BASE;
  const char *suffix = "Bytes";
  double number = bytes;
  int precision = 0;
  if (bytes == 1.0) suffix = "Byte";
  else if (bytes < base) {
    if (!isfinite(bytes)) return JINJA_CMETA_ERR_RENDER;
    number = trunc(bytes);
    if (number == 0.0) number = 0.0;
  } else {
    double unit = base * base;
    for (size_t i = 0u; i < sizeof(prefixes) / sizeof(prefixes[0]); ++i) {
      if (!binary) unit = prefixes[i].limit;
      suffix = binary ? prefixes[i].binary : prefixes[i].decimal;
      /* Compare against the exact integer cutoff; division still uses its nearest double. */
      const double cutoff = !binary && prefixes[i].rounded_down ? nextafter(unit, INFINITY) : unit;
      if (bytes < cutoff || i + 1u == sizeof(prefixes) / sizeof(prefixes[0])) break;
      if (binary) unit *= base;
    }
    number = base * bytes / unit;
    precision = FRACTION_DIGITS;
  }
  char text[JINJA_FLOAT_TOKEN_CAPACITY];
  size_t size;
  if (!jinja_float_format_fixed(number, precision, text, sizeof(text), &size)) return JINJA_CMETA_ERR_RENDER;
  const size_t offset = provider->shared.slice_byte_count;
  if (jinja_concat_write(text, size, provider) != 0 || jinja_concat_write(" ", 1u, provider) != 0 ||
      jinja_concat_write(suffix, strlen(suffix), provider) != 0) return provider->shared.status;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
      .string = vstr_from_buf(provider->shared.slice_bytes + offset, provider->shared.slice_byte_count - offset)};
  return JINJA_CMETA_OK;
}

enum { JINJA_FILTER_FIRST, JINJA_FILTER_SECOND, JINJA_FILTER_THIRD, JINJA_FILTER_FOURTH,
       JINJA_FILTER_FIFTH,
       JINJA_FILTER_MAX_PARAMETERS };

static JINJA_CMETA_STATUS jinja_bind_filter_arguments(JINJA_CMETA_EXPRESSION_KIND kind,
    const JINJA_CMETA_CALL_INPUT *input, size_t slots[JINJA_FILTER_MAX_PARAMETERS]) {
  static const struct {
    JINJA_CMETA_EXPRESSION_KIND kind;
    size_t count;
    const char *names[JINJA_FILTER_MAX_PARAMETERS];
  } signatures[] = {
    {JINJA_CMETA_EXPRESSION_DEFAULT, 2u, {"default_value", "boolean"}},
    {JINJA_CMETA_EXPRESSION_TO_INT, 2u, {"default", "base"}},
    {JINJA_CMETA_EXPRESSION_TO_FLOAT, 1u, {"default"}},
    {JINJA_CMETA_EXPRESSION_ROUND, 2u, {"precision", "method"}},
    {JINJA_CMETA_EXPRESSION_FILESIZEFORMAT, 1u, {"binary"}},
    {JINJA_CMETA_EXPRESSION_XMLATTR, 1u, {"autospace"}},
    {JINJA_CMETA_EXPRESSION_WORDWRAP, 4u, {"width", "break_long_words", "wrapstring", "break_on_hyphens"}},
    {JINJA_CMETA_EXPRESSION_TRIM, 1u, {"chars"}},
    {JINJA_CMETA_EXPRESSION_CENTER, 1u, {"width"}},
    {JINJA_CMETA_EXPRESSION_INDENT, 3u, {"width", "first", "blank"}},
    {JINJA_CMETA_EXPRESSION_TRUNCATE, 4u, {"length", "killwords", "end", "leeway"}},
    {JINJA_CMETA_EXPRESSION_BATCH, 2u, {"linecount", "fill_with"}},
    {JINJA_CMETA_EXPRESSION_SLICE_FILTER, 2u, {"slices", "fill_with"}},
    {JINJA_CMETA_EXPRESSION_SUM, 2u, {"attribute", "start"}},
    {JINJA_CMETA_EXPRESSION_MIN, 2u, {"case_sensitive", "attribute"}},
    {JINJA_CMETA_EXPRESSION_MAX, 2u, {"case_sensitive", "attribute"}},
    {JINJA_CMETA_EXPRESSION_SORT, 3u, {"reverse", "case_sensitive", "attribute"}},
    {JINJA_CMETA_EXPRESSION_DICTSORT, 3u, {"case_sensitive", "by", "reverse"}},
    {JINJA_CMETA_EXPRESSION_UNIQUE, 2u, {"case_sensitive", "attribute"}},
    {JINJA_CMETA_EXPRESSION_GROUPBY, 3u, {"attribute", "default", "case_sensitive"}},
    {JINJA_CMETA_EXPRESSION_URLIZE, 5u,
        {"trim_url_limit", "nofollow", "target", "rel", "extra_schemes"}},
    {JINJA_CMETA_EXPRESSION_TOJSON, 1u, {"indent"}},
    {JINJA_CMETA_EXPRESSION_JOIN, 2u, {"d", "attribute"}},
    {JINJA_CMETA_EXPRESSION_ATTR, 1u, {"name"}},
    {JINJA_CMETA_EXPRESSION_REPLACE, 3u, {"old", "new", "count"}}
  };
  size_t signature = SIZE_MAX, count = 0u;
  for (size_t i = 0u; i < JINJA_FILTER_MAX_PARAMETERS; ++i) slots[i] = SIZE_MAX;
  for (size_t i = 0u; i < sizeof(signatures) / sizeof(signatures[0]); ++i)
    if (signatures[i].kind == kind) { signature = i; count = signatures[i].count; break; }
  if (input->count > count) return JINJA_CMETA_ERR_RENDER;
  for (size_t i = 0u; i < input->count; ++i) {
    size_t slot = i < input->positional ? i : SIZE_MAX;
    if (slot == SIZE_MAX) {
      for (size_t j = 0u; j < count; ++j)
        if (jinja_name_equal(input->keywords[i].data, input->keywords[i].len, signatures[signature].names[j])) {
          slot = j;
          break;
        }
    }
    if (slot == SIZE_MAX || slots[slot] != SIZE_MAX) return JINJA_CMETA_ERR_RENDER;
    slots[slot] = i;
  }
  return JINJA_CMETA_OK;
}

/* Arguments leave the LIFO call workspace at construction; aliases share the
 * render-owned transform and its input cursor until the render is cleaned up. */
JINJA_CMETA_STATUS jinja_apply_filter(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, JINJA_CMETA_EXPRESSION_KIND kind, vstr name,
    JINJA_CMETA_VALUE *operand,
    const JINJA_CMETA_CALL_INPUT *input, JINJA_CMETA_VALUE *value) {
  if (kind == JINJA_CMETA_EXPRESSION_HOST_FILTER) {
    const JINJA_CMETA_CALLABLE *callable = jinja_cmeta_env_find_filter(
        provider->instance->templ->env, name);
    if (callable == NULL) return JINJA_CMETA_ERR_RENDER;
    return jinja_invoke_host_function(provider, callable, input, operand, value);
  }
  if (kind == JINJA_CMETA_EXPRESSION_FORMAT) {
    if (input->positional != 0u && input->positional != input->count) return JINJA_CMETA_ERR_RENDER;
    JINJA_CMETA_VALUE arguments = {.kind = JINJA_CMETA_VALUE_TUPLE,
        .collection_values = input->values, .collection_item_count = input->positional};
    if (input->count != input->positional) {
      JINJA_CMETA_STATUS status = jinja_build_mapping(provider, input->keywords, input->count,
          JINJA_CMETA_EXPRESSION_DICT_CALL, 0u, &arguments, input->values);
      if (status != JINJA_CMETA_OK) return status;
    }
    return jinja_format_value(provider, operand, &arguments, value);
  }
  if (kind == JINJA_CMETA_EXPRESSION_MAP || kind == JINJA_CMETA_EXPRESSION_SELECT ||
      kind == JINJA_CMETA_EXPRESSION_REJECT || kind == JINJA_CMETA_EXPRESSION_SELECTATTR ||
      kind == JINJA_CMETA_EXPRESSION_REJECTATTR)
    return jinja_transform_value(provider, context, kind, operand, input, value);
  JINJA_CMETA_VALUE *arguments = input->values;
  size_t slots[JINJA_FILTER_MAX_PARAMETERS];
  JINJA_CMETA_STATUS status = jinja_bind_filter_arguments(kind, input, slots);
  if (status != JINJA_CMETA_OK) return status;
  if (kind == JINJA_CMETA_EXPRESSION_FILESIZEFORMAT) {
    status = jinja_filesize_value(provider, operand,
        slots[JINJA_FILTER_FIRST] == SIZE_MAX ? NULL : &arguments[slots[JINJA_FILTER_FIRST]], value);
  } else if (kind == JINJA_CMETA_EXPRESSION_WORDCOUNT) {
    status = jinja_wordcount_value(provider, operand, value);
  } else if (kind == JINJA_CMETA_EXPRESSION_URLENCODE) {
    status = jinja_urlencode_value(provider, operand, value);
  } else if (kind == JINJA_CMETA_EXPRESSION_XMLATTR) {
    status = jinja_xmlattr_value(provider, operand,
        slots[JINJA_FILTER_FIRST] == SIZE_MAX ? NULL : &arguments[slots[JINJA_FILTER_FIRST]], value);
  } else if (kind == JINJA_CMETA_EXPRESSION_TO_INT || kind == JINJA_CMETA_EXPRESSION_TO_FLOAT ||
      kind == JINJA_CMETA_EXPRESSION_ROUND) {
    const JINJA_CMETA_VALUE *first = slots[JINJA_FILTER_FIRST] == SIZE_MAX ? NULL :
        &arguments[slots[JINJA_FILTER_FIRST]];
    const JINJA_CMETA_VALUE *second = slots[JINJA_FILTER_SECOND] == SIZE_MAX ? NULL :
        &arguments[slots[JINJA_FILTER_SECOND]];
    status = kind == JINJA_CMETA_EXPRESSION_ROUND
        ? jinja_round_value(provider, operand, first, second, value)
        : jinja_convert_number(provider, operand, kind, first, second, value);
  } else if (kind == JINJA_CMETA_EXPRESSION_INDENT || kind == JINJA_CMETA_EXPRESSION_TRUNCATE ||
      kind == JINJA_CMETA_EXPRESSION_WORDWRAP) {
    const JINJA_CMETA_VALUE *parameters[JINJA_FILTER_MAX_PARAMETERS];
    for (size_t i = 0u; i < JINJA_FILTER_MAX_PARAMETERS; ++i)
      parameters[i] = slots[i] == SIZE_MAX ? NULL : &arguments[slots[i]];
    status = kind == JINJA_CMETA_EXPRESSION_INDENT
        ? jinja_indent_value(provider, operand, parameters, value)
        : kind == JINJA_CMETA_EXPRESSION_TRUNCATE
            ? jinja_truncate_value(provider, operand, parameters, value)
            : jinja_wordwrap_value(provider, operand, parameters, value);
  } else if (kind == JINJA_CMETA_EXPRESSION_SLICE_FILTER) {
    if (slots[JINJA_FILTER_FIRST] == SIZE_MAX) return JINJA_CMETA_ERR_RENDER;
    status = jinja_slicer_value(provider, operand, &arguments[slots[JINJA_FILTER_FIRST]],
        slots[JINJA_FILTER_SECOND] == SIZE_MAX ? NULL : &arguments[slots[JINJA_FILTER_SECOND]], value);
  } else if (kind == JINJA_CMETA_EXPRESSION_BATCH) {
    if (slots[JINJA_FILTER_FIRST] == SIZE_MAX) return JINJA_CMETA_ERR_RENDER;
    status = jinja_batch_value(provider, operand, &arguments[slots[JINJA_FILTER_FIRST]],
        slots[JINJA_FILTER_SECOND] == SIZE_MAX ? NULL : &arguments[slots[JINJA_FILTER_SECOND]], value);
  } else if (kind == JINJA_CMETA_EXPRESSION_REPLACE) {
    if (slots[JINJA_FILTER_FIRST] == SIZE_MAX || slots[JINJA_FILTER_SECOND] == SIZE_MAX)
      return JINJA_CMETA_ERR_RENDER;
    const JINJA_CMETA_VALUE *count = slots[JINJA_FILTER_THIRD] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_THIRD]];
    status = jinja_replace_value(provider, operand, &arguments[slots[JINJA_FILTER_FIRST]],
                                &arguments[slots[JINJA_FILTER_SECOND]], count, value);
  } else if (kind == JINJA_CMETA_EXPRESSION_ATTR) {
    if (input->count != 1u)
      return JINJA_CMETA_ERR_RENDER;
    status = jinja_attr_value(provider, operand, &arguments[0], value);
  } else if (kind == JINJA_CMETA_EXPRESSION_JOIN) {
    const JINJA_CMETA_VALUE *delimiter = slots[JINJA_FILTER_FIRST] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_FIRST]];
    const JINJA_CMETA_VALUE *attribute = slots[JINJA_FILTER_SECOND] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_SECOND]];
    status = jinja_join_value(provider, operand, delimiter, attribute, value);
  } else if (kind == JINJA_CMETA_EXPRESSION_SUM) {
    const JINJA_CMETA_VALUE *attribute = slots[JINJA_FILTER_FIRST] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_FIRST]];
    const JINJA_CMETA_VALUE *start = slots[JINJA_FILTER_SECOND] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_SECOND]];
    status = jinja_sum_value(provider, operand, attribute, start, value);
  } else if (kind == JINJA_CMETA_EXPRESSION_MIN || kind == JINJA_CMETA_EXPRESSION_MAX) {
    const JINJA_CMETA_VALUE *case_sensitive = slots[JINJA_FILTER_FIRST] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_FIRST]];
    const JINJA_CMETA_VALUE *attribute = slots[JINJA_FILTER_SECOND] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_SECOND]];
    status = jinja_minmax_value(provider, operand, case_sensitive, attribute,
        kind == JINJA_CMETA_EXPRESSION_MAX, value);
  } else if (kind == JINJA_CMETA_EXPRESSION_SORT) {
    const JINJA_CMETA_VALUE *reverse = slots[JINJA_FILTER_FIRST] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_FIRST]];
    const JINJA_CMETA_VALUE *case_sensitive = slots[JINJA_FILTER_SECOND] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_SECOND]];
    const JINJA_CMETA_VALUE *attribute = slots[JINJA_FILTER_THIRD] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_THIRD]];
    status = jinja_sort_value(provider, operand, reverse, case_sensitive, attribute, value);
  } else if (kind == JINJA_CMETA_EXPRESSION_DICTSORT) {
    const JINJA_CMETA_VALUE *case_sensitive = slots[JINJA_FILTER_FIRST] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_FIRST]];
    const JINJA_CMETA_VALUE *by = slots[JINJA_FILTER_SECOND] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_SECOND]];
    const JINJA_CMETA_VALUE *reverse = slots[JINJA_FILTER_THIRD] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_THIRD]];
    status = jinja_dictsort_value(provider, operand, case_sensitive, by, reverse, value);
  } else if (kind == JINJA_CMETA_EXPRESSION_UNIQUE) {
    const JINJA_CMETA_VALUE *case_sensitive = slots[JINJA_FILTER_FIRST] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_FIRST]];
    const JINJA_CMETA_VALUE *attribute = slots[JINJA_FILTER_SECOND] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_SECOND]];
    status = jinja_unique_value(provider, operand, case_sensitive, attribute, value);
  } else if (kind == JINJA_CMETA_EXPRESSION_GROUPBY) {
    if (slots[JINJA_FILTER_FIRST] == SIZE_MAX) return JINJA_CMETA_ERR_RENDER;
    const JINJA_CMETA_VALUE *attribute = &arguments[slots[JINJA_FILTER_FIRST]];
    const JINJA_CMETA_VALUE *default_value = slots[JINJA_FILTER_SECOND] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_SECOND]];
    const JINJA_CMETA_VALUE *case_sensitive = slots[JINJA_FILTER_THIRD] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_THIRD]];
    status = jinja_groupby_value(provider, operand, attribute, default_value, case_sensitive, value);
  } else if (kind == JINJA_CMETA_EXPRESSION_PPRINT) {
    status = jinja_pprint_value(provider, operand, value);
  } else if (kind == JINJA_CMETA_EXPRESSION_RANDOM) {
    status = jinja_random_value(provider, operand, value);
  } else if (kind == JINJA_CMETA_EXPRESSION_STRIPTAGS) {
    status = jinja_striptags_value(provider, operand, value);
  } else if (kind == JINJA_CMETA_EXPRESSION_URLIZE) {
    const JINJA_CMETA_VALUE *trim = slots[JINJA_FILTER_FIRST] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_FIRST]];
    const JINJA_CMETA_VALUE *nofollow = slots[JINJA_FILTER_SECOND] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_SECOND]];
    const JINJA_CMETA_VALUE *target = slots[JINJA_FILTER_THIRD] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_THIRD]];
    const JINJA_CMETA_VALUE *rel = slots[JINJA_FILTER_FOURTH] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_FOURTH]];
    const JINJA_CMETA_VALUE *extra = slots[JINJA_FILTER_FIFTH] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_FIFTH]];
    status = jinja_urlize_value(provider, operand, trim, nofollow, target, rel, extra, value);
  } else if (kind == JINJA_CMETA_EXPRESSION_TOJSON) {
    const JINJA_CMETA_VALUE *indent = slots[JINJA_FILTER_FIRST] == SIZE_MAX
        ? NULL : &arguments[slots[JINJA_FILTER_FIRST]];
    status = jinja_tojson_value(provider, operand, indent, value);
  } else if (kind == JINJA_CMETA_EXPRESSION_TRIM ||
      kind == JINJA_CMETA_EXPRESSION_CENTER) {
    const JINJA_CMETA_VALUE *parameter =
        input->count == 0u ? NULL : &arguments[0];
    status = kind == JINJA_CMETA_EXPRESSION_TRIM
        ? jinja_trim_value(provider, operand, parameter, value)
        : jinja_center_value(provider, operand, parameter, value);
  } else if (kind != JINJA_CMETA_EXPRESSION_DEFAULT) {
    if (kind == JINJA_CMETA_EXPRESSION_CAPITALIZE)
      status = jinja_capitalize_value(provider, operand, value);
    else if (kind == JINJA_CMETA_EXPRESSION_TITLE)
      status = jinja_title_value(provider, operand, value);
    else if (kind == JINJA_CMETA_EXPRESSION_LENGTH)
      status = jinja_value_length(provider, operand, value);
    else if (kind == JINJA_CMETA_EXPRESSION_TO_LIST)
      status = jinja_materialize_list(provider, operand, value);
    else if (kind == JINJA_CMETA_EXPRESSION_ITEMS)
      status = jinja_create_iterator(provider, operand, JINJA_CMETA_ITERATOR_ITEMS, value);
    else if (kind == JINJA_CMETA_EXPRESSION_REVERSE)
      status = jinja_reverse_value(provider, operand, value);
    else if (kind == JINJA_CMETA_EXPRESSION_ABS)
      status = jinja_absolute_value(provider, operand, value);
    else if (kind == JINJA_CMETA_EXPRESSION_TO_STRING)
      status = jinja_string_value(provider, operand, value);
    else if (kind == JINJA_CMETA_EXPRESSION_UPPER || kind == JINJA_CMETA_EXPRESSION_LOWER)
      status = jinja_case_value(provider, operand,
          kind == JINJA_CMETA_EXPRESSION_UPPER ? SALTS_UNICODE_CASE_UPPER : SALTS_UNICODE_CASE_LOWER,
          value);
    else if (kind == JINJA_CMETA_EXPRESSION_SAFE ||
             kind == JINJA_CMETA_EXPRESSION_ESCAPE ||
             kind == JINJA_CMETA_EXPRESSION_FORCEESCAPE)
      status = jinja_safety_value(provider, operand, kind, value);
    else
      status = jinja_sequence_edge(provider, operand,
                                   kind == JINJA_CMETA_EXPRESSION_LAST, value);
  } else {
    int boolean = 0;
    int truthy = 1;
    if (slots[JINJA_FILTER_SECOND] != SIZE_MAX) {
      status = jinja_value_truthy(provider, &arguments[slots[JINJA_FILTER_SECOND]], &boolean);
    }
    if (status == JINJA_CMETA_OK && boolean)
      status = jinja_value_truthy(provider, operand, &truthy);
    if (status != JINJA_CMETA_OK) return status;
    if (operand->kind == JINJA_CMETA_VALUE_UNDEFINED || !truthy)
      *value = slots[JINJA_FILTER_FIRST] != SIZE_MAX
                   ? arguments[slots[JINJA_FILTER_FIRST]]
                   : (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
                                         .string = vstr_from_cstr("")};
    else *value = *operand;
  }
  return status;
}


JINJA_CMETA_STATUS jinja_apply_test(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_TEST_KIND kind, vstr name, JINJA_CMETA_VALUE *operand,
    const JINJA_CMETA_CALL_INPUT *input, size_t depth, JINJA_CMETA_VALUE *value) {
  int result = 0;
  JINJA_CMETA_STATUS status;
  if (kind == JINJA_CMETA_TEST_HOST) {
    const JINJA_CMETA_CALLABLE *callable = jinja_cmeta_env_find_test(
        provider->instance->templ->env, name);
    JINJA_CMETA_VALUE host_result;
    if (callable == NULL) return JINJA_CMETA_ERR_RENDER;
    status = jinja_invoke_host_function(provider, callable, input, operand, &host_result);
    if (status != JINJA_CMETA_OK) return status;
    if (host_result.kind != JINJA_CMETA_VALUE_BOOL) return JINJA_CMETA_ERR_RENDER;
    *value = host_result;
    return JINJA_CMETA_OK;
  }
  for (size_t i = input->positional; i < input->count; ++i) {
    vstr keyword = input->keywords[i];
    if (!((kind == JINJA_CMETA_TEST_DIVISIBLEBY &&
           jinja_name_equal(keyword.data, keyword.len, "num")) ||
          (kind == JINJA_CMETA_TEST_IN &&
           jinja_name_equal(keyword.data, keyword.len, "seq")) ||
          (kind == JINJA_CMETA_TEST_SAMEAS &&
           jinja_name_equal(keyword.data, keyword.len, "other"))))
      return JINJA_CMETA_ERR_RENDER;
  }
  if (kind == JINJA_CMETA_TEST_SAMEAS) {
    if (input->count != 1u) return JINJA_CMETA_ERR_RENDER;
    status = jinja_same_value(&provider->shared.semantics, operand, &input->values[0], &result);
  } else if (kind == JINJA_CMETA_TEST_DIVISIBLEBY) {
    if (input->count != 1u) return JINJA_CMETA_ERR_RENDER;
    status = jinja_value_divisibleby(provider->shared.semantics.max_string_bytes, operand, &input->values[0], &result);
  } else if (kind == JINJA_CMETA_TEST_IN) {
    if (input->count != 1u) return JINJA_CMETA_ERR_RENDER;
    status = jinja_compare_values(&provider->shared.semantics, operand, &input->values[0],
        JINJA_CMETA_COMPARISON_IN, depth + 1u, &result);
  } else if (kind >= JINJA_CMETA_TEST_EQUAL && kind <= JINJA_CMETA_TEST_GREATER_EQUAL) {
    static const JINJA_CMETA_COMPARISON_KIND comparisons[] = {
      JINJA_CMETA_COMPARISON_EQUAL, JINJA_CMETA_COMPARISON_NOT_EQUAL,
      JINJA_CMETA_COMPARISON_LESS, JINJA_CMETA_COMPARISON_LESS_EQUAL,
      JINJA_CMETA_COMPARISON_GREATER, JINJA_CMETA_COMPARISON_GREATER_EQUAL
    };
    if (input->count != 1u) return JINJA_CMETA_ERR_RENDER;
    status = jinja_compare_values(&provider->shared.semantics, operand, &input->values[0],
        comparisons[kind - JINJA_CMETA_TEST_EQUAL], depth + 1u, &result);
  } else {
    if (input->count != 0u) return JINJA_CMETA_ERR_RENDER;
    status = jinja_value_test(provider, operand, kind, &result);
  }
  if (status != JINJA_CMETA_OK) return status;
  value->kind = JINJA_CMETA_VALUE_BOOL;
  value->boolean = result != 0;
  return JINJA_CMETA_OK;
}


int jinja_concat_write(const char *text, size_t size, void *opaque) {
  JINJA_CMETA_PROVIDER *provider = (JINJA_CMETA_PROVIDER *)opaque;
  if (!jinja_string_bytes_fit(provider, size)) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_CAPACITY);
    return -1;
  }
  if (size == 0u) return 0;
  if (provider->shared.slice_bytes == NULL) {
    provider->shared.slice_bytes = (char *)jinja_provider_allocate(provider, provider->shared.semantics.max_string_bytes, sizeof(char));
    if (provider->shared.slice_bytes == NULL) {
      jinja_provider_fail(provider, provider->shared.status);
      return -1;
    }
  }
  memcpy(provider->shared.slice_bytes + provider->shared.slice_byte_count, text, size);
  provider->shared.slice_byte_count += size;
  return 0;
}

JINJA_CMETA_STATUS jinja_repeat_string(JINJA_CMETA_PROVIDER *provider,
                                              const JINJA_CMETA_VALUE *sequence,
                                              const JINJA_CMETA_VALUE *multiplier,
                                              JINJA_CMETA_VALUE *result) {
  int64_t repetitions;
  int valid;
  size_t offset = provider->shared.slice_byte_count;
  size_t bytes = 0u;
  size_t i;
  JINJA_CMETA_SCALAR scalar;
  JINJA_CMETA_STATUS status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, multiplier, &repetitions, &valid);
  if (status != JINJA_CMETA_OK) return status;
  if (!valid) return JINJA_CMETA_ERR_RENDER;
  status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, sequence, &scalar);
  if (status != JINJA_CMETA_OK) return status;
  if (repetitions == 1 && !jinja_value_is_safe(sequence)) {
    *result = *sequence;
    return JINJA_CMETA_OK;
  }
  if (offset > provider->shared.semantics.max_string_bytes) return JINJA_CMETA_ERR_CAPACITY;
  if (repetitions > 0 && scalar.size != 0u) {
    if ((uint64_t)repetitions > (provider->shared.semantics.max_string_bytes - offset) / scalar.size)
      return JINJA_CMETA_ERR_CAPACITY;
    bytes = (size_t)repetitions * scalar.size;
    for (i = 0u; i < bytes; i += scalar.size)
      if (jinja_concat_write((const char *)scalar.data, scalar.size, provider) != 0)
        return provider->shared.status;
  }
  *result = (JINJA_CMETA_VALUE){
      .kind = JINJA_CMETA_VALUE_STRING,
      .string_safe = jinja_value_is_safe(sequence),
      .string =
          bytes == 0u ? vstr_from_cstr("") : vstr_from_buf(provider->shared.slice_bytes + offset, bytes)};
  return JINJA_CMETA_OK;
}

static int jinja_string_write(const char *text, size_t size, void *opaque) {
  JINJA_CMETA_STRING_OUTPUT *output = (JINJA_CMETA_STRING_OUTPUT *)opaque;
  JINJA_CMETA_PROVIDER *provider = output->provider;
  if (!jinja_string_bytes_fit(provider, size) ||
      !jinja_cmeta_string_append_fits(jinja_cmeta_text_length(&output->bytes), size, SIZE_MAX)) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_CAPACITY);
    return -1;
  }
  if (size == 0u) return 0;
  JINJA_CMETA_STATUS status = JINJA_CMETA_OK;
  if (output->bytes.bytes == NULL)
    status = jinja_cmeta_text_init(&output->bytes, provider->shared.memory);
  if (status == JINJA_CMETA_OK)
    status = jinja_cmeta_text_append(&output->bytes, text, size);
  if (status != JINJA_CMETA_OK) {
    jinja_provider_fail(provider, status);
    return -1;
  }
  provider->shared.pending_string_bytes += size;
  return 0;
}

static JINJA_CMETA_STATUS jinja_concat_operand(JINJA_CMETA_STRING_OUTPUT *output,
                                               JINJA_CMETA_VALUE *value) {
  JINJA_CMETA_PROVIDER *provider = output->provider;
  if (value->kind == JINJA_CMETA_VALUE_UNDEFINED) return JINJA_CMETA_OK;
  if (value->kind == JINJA_CMETA_VALUE_MODULE) {
    if (value->instance == NULL || value->instance->module_state != JINJA_CMETA_MODULE_READY)
      return JINJA_CMETA_ERR_METADATA;
    const vstr body = value->instance->module_body;
    return jinja_string_write(body.data, body.len, output) == 0
        ? JINJA_CMETA_OK : provider->shared.status;
  }
  if (value->kind == JINJA_CMETA_VALUE_STRING ||
      (value->kind == JINJA_CMETA_VALUE_BORROWED && value->borrowed.desc != NULL &&
       value->borrowed.desc->kind == CMETA_DATA_STRING)) {
    JINJA_CMETA_SCALAR scalar;
    JINJA_CMETA_STATUS status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, value, &scalar);
    if (status != JINJA_CMETA_OK) return status;
    return jinja_string_write((const char *)scalar.data, scalar.size, output) == 0
               ? JINJA_CMETA_OK
               : provider->shared.status;
  }
  return jinja_dump_value_repr(provider, value, 0u, jinja_string_write, output);
}

static JINJA_CMETA_STATUS jinja_string_finish(JINJA_CMETA_STRING_OUTPUT *output,
    JINJA_CMETA_STATUS status, JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_PROVIDER *provider = output->provider;
  if (provider->shared.status != JINJA_CMETA_OK) status = provider->shared.status;
  const size_t size = jinja_cmeta_text_length(&output->bytes);
  provider->shared.pending_string_bytes -= size;
  if (status == JINJA_CMETA_OK) {
    const size_t offset = provider->shared.slice_byte_count;
    if (jinja_concat_write(jinja_cmeta_text_data(&output->bytes), size, provider) != 0) status = provider->shared.status;
    else *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
        .string = size == 0u ? vstr_from_cstr("") : vstr_from_buf(provider->shared.slice_bytes + offset, size)};
  }
  jinja_cmeta_text_destroy(&output->bytes);
  return status;
}

JINJA_CMETA_STATUS jinja_case_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, unicode_case_mode mode, JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_STRING_OUTPUT output = {.provider = provider};
  JINJA_CMETA_VALUE string;
  JINJA_CMETA_STATUS status = jinja_string_value(provider, operand, &string);
  if (status != JINJA_CMETA_OK) return status;
  const unicode_status case_status = unicode_case_transform(
      string.string, mode, jinja_string_write, &output);
  if (case_status == SALTS_UNICODE_ERR_CALLBACK) status = provider->shared.status;
  else if (case_status != SALTS_UNICODE_OK) status = JINJA_CMETA_ERR_METADATA;
  status = jinja_string_finish(&output, status, result);
  if (status == JINJA_CMETA_OK) result->string_safe = string.string_safe;
  return status;
}

typedef struct JINJA_CMETA_CASE_SKIP_OUTPUT {
  JINJA_CMETA_STRING_OUTPUT *output;
  size_t skip;
} JINJA_CMETA_CASE_SKIP_OUTPUT;

static int jinja_case_count_write(const char *bytes, size_t size, void *opaque) {
  size_t *count = (size_t *)opaque;
  if (bytes == NULL || count == NULL || size > SIZE_MAX - *count) return -1;
  *count += size;
  return 0;
}

static int jinja_case_skip_write(const char *bytes, size_t size, void *opaque) {
  JINJA_CMETA_CASE_SKIP_OUTPUT *skip = (JINJA_CMETA_CASE_SKIP_OUTPUT *)opaque;
  if (bytes == NULL || skip == NULL || skip->output == NULL) return -1;
  if (size <= skip->skip) {
    skip->skip -= size;
    return 0;
  }
  bytes += skip->skip;
  size -= skip->skip;
  skip->skip = 0u;
  return jinja_string_write(bytes, size, skip->output);
}

JINJA_CMETA_STATUS jinja_capitalize_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_STRING_OUTPUT output = {.provider = provider};
  JINJA_CMETA_VALUE string;
  unicode_scalar first = {0};
  size_t cursor = 0u;
  size_t lowered_first_size = 0u;
  JINJA_CMETA_STATUS status = jinja_string_value(provider, operand, &string);
  if (status != JINJA_CMETA_OK) return status;
  while (cursor < string.string.len) {
    if (unicode_utf8_next(string.string, &cursor, &first) != SALTS_UNICODE_OK) {
      status = JINJA_CMETA_ERR_METADATA;
      break;
    }
  }
  cursor = 0u;
  if (status == JINJA_CMETA_OK && string.string.len != 0u &&
      unicode_utf8_next(string.string, &cursor, &first) != SALTS_UNICODE_OK)
    status = JINJA_CMETA_ERR_METADATA;
  if (status == JINJA_CMETA_OK && string.string.len != 0u) {
    const vstr first_input = vstr_from_buf(string.string.data, first.byte_length);
    unicode_status case_status = unicode_case_transform(
        first_input, SALTS_UNICODE_CASE_TITLE, jinja_string_write, &output);
    if (case_status == SALTS_UNICODE_ERR_CALLBACK) status = provider->shared.status;
    else if (case_status != SALTS_UNICODE_OK) status = JINJA_CMETA_ERR_METADATA;
    if (status == JINJA_CMETA_OK) {
      case_status = unicode_case_transform(first_input, SALTS_UNICODE_CASE_LOWER,
          jinja_case_count_write, &lowered_first_size);
      if (case_status != SALTS_UNICODE_OK) status = JINJA_CMETA_ERR_METADATA;
    }
    if (status == JINJA_CMETA_OK) {
      JINJA_CMETA_CASE_SKIP_OUTPUT skip = {.output = &output, .skip = lowered_first_size};
      case_status = unicode_case_transform(
          string.string, SALTS_UNICODE_CASE_LOWER, jinja_case_skip_write, &skip);
      if (case_status == SALTS_UNICODE_ERR_CALLBACK) status = provider->shared.status;
      else if (case_status != SALTS_UNICODE_OK || skip.skip != 0u) status = JINJA_CMETA_ERR_METADATA;
    }
  }
  status = jinja_string_finish(&output, status, result);
  if (status == JINJA_CMETA_OK) result->string_safe = string.string_safe;
  return status;
}

static JINJA_CMETA_STATUS jinja_title_segment(JINJA_CMETA_PROVIDER *provider,
    vstr segment, JINJA_CMETA_STRING_OUTPUT *output) {
  unicode_scalar first = {0};
  size_t cursor = 0u;
  size_t lowered_first_size = 0u;
  if (segment.len == 0u) return JINJA_CMETA_OK;
  if (unicode_utf8_next(segment, &cursor, &first) != SALTS_UNICODE_OK)
    return JINJA_CMETA_ERR_METADATA;
  const vstr first_input = vstr_from_buf(segment.data, first.byte_length);
  unicode_status case_status = unicode_case_transform(
      first_input, SALTS_UNICODE_CASE_UPPER, jinja_string_write, output);
  if (case_status == SALTS_UNICODE_ERR_CALLBACK) return provider->shared.status;
  if (case_status != SALTS_UNICODE_OK) return JINJA_CMETA_ERR_METADATA;
  case_status = unicode_case_transform(first_input, SALTS_UNICODE_CASE_LOWER,
      jinja_case_count_write, &lowered_first_size);
  if (case_status != SALTS_UNICODE_OK) return JINJA_CMETA_ERR_METADATA;
  JINJA_CMETA_CASE_SKIP_OUTPUT skip = {.output = output, .skip = lowered_first_size};
  case_status = unicode_case_transform(segment, SALTS_UNICODE_CASE_LOWER,
      jinja_case_skip_write, &skip);
  if (case_status == SALTS_UNICODE_ERR_CALLBACK) return provider->shared.status;
  return case_status == SALTS_UNICODE_OK && skip.skip == 0u
      ? JINJA_CMETA_OK : JINJA_CMETA_ERR_METADATA;
}

static int jinja_title_separator(unicode_scalar scalar) {
  return scalar.value == '-' || scalar.value == '(' || scalar.value == '{' ||
      scalar.value == '[' || scalar.value == '<' ||
      (scalar.properties & SALTS_UNICODE_PROPERTY_WHITE_SPACE) != 0u ||
      (scalar.value >= 0x1cu && scalar.value <= 0x1fu);
}

JINJA_CMETA_STATUS jinja_title_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_STRING_OUTPUT output = {.provider = provider};
  JINJA_CMETA_VALUE string;
  size_t cursor = 0u;
  size_t segment_start = 0u;
  JINJA_CMETA_STATUS status = jinja_string_value(provider, operand, &string);
  while (status == JINJA_CMETA_OK && cursor < string.string.len) {
    unicode_scalar scalar;
    if (unicode_utf8_next(string.string, &cursor, &scalar) != SALTS_UNICODE_OK)
      status = JINJA_CMETA_ERR_METADATA;
  }
  cursor = 0u;
  while (status == JINJA_CMETA_OK && cursor < string.string.len) {
    unicode_scalar scalar;
    const size_t scalar_start = cursor;
    if (unicode_utf8_next(string.string, &cursor, &scalar) != SALTS_UNICODE_OK)
      status = JINJA_CMETA_ERR_METADATA;
    else if (jinja_title_separator(scalar)) {
      status = jinja_title_segment(provider,
          vstr_from_buf(string.string.data + segment_start, scalar_start - segment_start), &output);
      if (status == JINJA_CMETA_OK &&
          jinja_string_write(string.string.data + scalar_start, cursor - scalar_start, &output) != 0)
        status = provider->shared.status;
      segment_start = cursor;
    }
  }
  if (status == JINJA_CMETA_OK)
    status = jinja_title_segment(provider,
        vstr_from_buf(string.string.data + segment_start, string.string.len - segment_start), &output);
  status = jinja_string_finish(&output, status, result);
  if (status == JINJA_CMETA_OK) result->string_safe = string.string_safe;
  return status;
}

/* Repr may run filtered-loop macros. Each conversion owns its unpublished bytes;
 * a completed child can therefore publish stable views without joining its parent.
 * O(output bytes) copying/temporary storage; all live payload shares one byte budget. */
JINJA_CMETA_STATUS jinja_concat_values(JINJA_CMETA_PROVIDER *provider,
                                              JINJA_CMETA_VALUE *left, JINJA_CMETA_VALUE *right,
                                              JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_STRING_OUTPUT output = {.provider = provider};
  JINJA_CMETA_STATUS status = jinja_concat_operand(&output, left);
  if (status == JINJA_CMETA_OK) status = jinja_concat_operand(&output, right);
  return jinja_string_finish(&output, status, result);
}

typedef struct JINJA_CMETA_FORMAT_SPEC {
  size_t width;
  int precision, left, zero, alternate, safe;
  char conversion, sign;
} JINJA_CMETA_FORMAT_SPEC;

static JINJA_CMETA_STATUS jinja_format_next(const JINJA_CMETA_VALUE *arguments,
    size_t *cursor, JINJA_CMETA_VALUE *value) {
  const size_t count = arguments->kind == JINJA_CMETA_VALUE_TUPLE ? arguments->collection_item_count : 1u;
  if (*cursor == count) return JINJA_CMETA_ERR_RENDER;
  *value = arguments->kind == JINJA_CMETA_VALUE_TUPLE ? arguments->collection_values[*cursor] : *arguments;
  ++*cursor;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_format_dimension(JINJA_CMETA_PROVIDER *provider,
    vstr text, const JINJA_CMETA_VALUE *arguments, size_t *cursor, int64_t *dimension) {
  *dimension = 0;
  if (text.len != 0u && text.data[0] == '*') {
    JINJA_CMETA_VALUE value;
    int valid = 0;
    JINJA_CMETA_STATUS status = jinja_format_next(arguments, cursor, &value);
    if (status == JINJA_CMETA_OK) status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, &value, dimension, &valid);
    return status != JINJA_CMETA_OK ? status : valid ? JINJA_CMETA_OK : JINJA_CMETA_ERR_RENDER;
  }
  for (size_t i = 0u; i < text.len; ++i) {
    const int digit = text.data[i] - '0';
    if (*dimension > (INT_MAX - digit) / JINJA_CMETA_DECIMAL_RADIX) return JINJA_CMETA_ERR_CAPACITY;
    *dimension = *dimension * JINJA_CMETA_DECIMAL_RADIX + digit;
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_format_padding(JINJA_CMETA_STRING_OUTPUT *output,
    char character, size_t count) {
  enum { FORMAT_PADDING_CHUNK = 64 };
  char bytes[FORMAT_PADDING_CHUNK];
  if (!jinja_string_bytes_fit(output->provider, count)) return JINJA_CMETA_ERR_CAPACITY;
  memset(bytes, character, sizeof(bytes));
  while (count != 0u) {
    const size_t chunk = count < sizeof(bytes) ? count : sizeof(bytes);
    if (jinja_string_write(bytes, chunk, output) != 0) return output->provider->shared.status;
    count -= chunk;
  }
  return JINJA_CMETA_OK;
}

typedef struct JINJA_CMETA_FORMAT_TEXT {
  JINJA_CMETA_STRING_OUTPUT *output;
  int escape, ascii;
} JINJA_CMETA_FORMAT_TEXT;

static int jinja_format_text_write(const char *bytes, size_t size, void *opaque) {
  JINJA_CMETA_FORMAT_TEXT *text = (JINJA_CMETA_FORMAT_TEXT *)opaque;
  if (!text->ascii)
    return text->escape ? jinja_html_write(bytes, size, jinja_string_write, text->output)
        : jinja_string_write(bytes, size, text->output);
  vstr rest = vstr_from_buf(bytes, size);
  uint32_t cp;
  while (vstr_utf8_next(&rest, &cp)) {
    enum { ASCII_LIMIT = 128, LATIN1_LIMIT = 256, BMP_LIMIT = 65536, ASCII_ESCAPE_CAPACITY = 11 };
    char escaped[ASCII_ESCAPE_CAPACITY];
    size_t length;
    if (cp < ASCII_LIMIT) { escaped[0] = (char)cp; length = 1u; }
    else length = (size_t)snprintf(escaped, sizeof(escaped),
        cp < LATIN1_LIMIT ? "\\x%02x" : cp < BMP_LIMIT ? "\\u%04x" : "\\U%08x", (unsigned)cp);
    int written = text->escape ? jinja_html_write(escaped, length, jinja_string_write, text->output)
        : jinja_string_write(escaped, length, text->output);
    if (written != 0) return -1;
  }
  return 0;
}

/* Markup's decimal/float conversions use int()/float(); ordinary % conversions
 * require numeric values. No int-filter default or float fallback applies here. */
static JINJA_CMETA_STATUS jinja_format_number(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_FORMAT_SPEC *spec, const JINJA_CMETA_VALUE *value, JINJA_CMETA_SCALAR *number) {
  const int decimal = strchr("diu", spec->conversion) != NULL;
  const int integral = decimal || strchr("oxX", spec->conversion) != NULL;
  JINJA_CMETA_STATUS status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, value, number);
  if (status != JINJA_CMETA_OK) return status;
  if (spec->safe && integral && !decimal) return JINJA_CMETA_ERR_RENDER;
  if (number->kind == JINJA_CMETA_SCALAR_STRING && spec->safe) {
    JINJA_CMETA_NUMERIC_TEXT text;
    status = jinja_numeric_text(provider, number, &text);
    if (status != JINJA_CMETA_OK) return status;
    if (text.data == NULL) return JINJA_CMETA_ERR_RENDER;
    int valid = 0;
    if (decimal) {
      status = jinja_integer_text(text.data, text.len, JINJA_CMETA_DECIMAL_RADIX, &number->sint, &valid);
      number->kind = JINJA_CMETA_SCALAR_SINT;
    } else {
      valid = jinja_float_parse_text(text.data, text.len, &number->floating);
      number->kind = JINJA_CMETA_SCALAR_FLOAT;
    }
    jinja_cmeta_memory_drop(text.data);
    if (status != JINJA_CMETA_OK || !valid) return status != JINJA_CMETA_OK ? status : JINJA_CMETA_ERR_RENDER;
  }
  if (!jinja_scalar_is_numeric(number->kind)) return JINJA_CMETA_ERR_RENDER;
  if (integral && number->kind == JINJA_CMETA_SCALAR_FLOAT) {
    if (!decimal) return JINJA_CMETA_ERR_RENDER;
    JINJA_CMETA_VALUE converted;
    status = jinja_float_to_integer(number->floating, &converted);
    if (status != JINJA_CMETA_OK) return status;
    number->kind = JINJA_CMETA_SCALAR_SINT;
    number->sint = converted.integer;
  }
  return JINJA_CMETA_OK;
}

/* Field scratch is call-local; the assembled format output is published once.
 * Scanning/padding is linear in output bytes, plus existing dictionary lookup. */
static JINJA_CMETA_STATUS jinja_format_field(JINJA_CMETA_STRING_OUTPUT *output,
    const JINJA_CMETA_FORMAT_SPEC *spec, JINJA_CMETA_VALUE *value) {
  enum { FORMAT_DIGITS_CAPACITY = 3 * sizeof(uint64_t) + 1, FORMAT_PREFIX_CAPACITY = 3,
         FORMAT_DEFAULT_PRECISION = 6 };
  JINJA_CMETA_PROVIDER *provider = output->provider;
  JINJA_CMETA_STRING_OUTPUT scratch = {.provider = provider};
  JINJA_CMETA_STATUS status = JINJA_CMETA_OK;
  char digits[FORMAT_DIGITS_CAPACITY], prefix[FORMAT_PREFIX_CAPACITY];
  size_t prefix_length = 0u, zeros = 0u;
  vstr content = {0};
  const int numeric = strchr("diuoxXeEfFgG", spec->conversion) != NULL;
  if (!numeric) {
    if (spec->conversion == 'c') {
      if (spec->safe) { status = JINJA_CMETA_ERR_RENDER; goto cleanup; }
      JINJA_CMETA_SCALAR scalar;
      status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, value, &scalar);
      if (status != JINJA_CMETA_OK) goto cleanup;
      if (scalar.kind == JINJA_CMETA_SCALAR_STRING) {
        content = vstr_from_buf((const char *)scalar.data, scalar.size);
        if (vstr_utf8_len(content) != 1u) { status = JINJA_CMETA_ERR_RENDER; goto cleanup; }
      } else {
        int valid;
        int64_t cp;
        status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, value, &cp, &valid);
        if (status != JINJA_CMETA_OK) goto cleanup;
        if (!valid || cp < 0 || cp > UINT32_MAX || tstr_utf8_codepoint_size((uint32_t)cp) == 0u) {
          status = JINJA_CMETA_ERR_RENDER; goto cleanup;
        }
        if (!jinja_string_bytes_fit(provider, tstr_utf8_codepoint_size((uint32_t)cp))) {
          status = JINJA_CMETA_ERR_CAPACITY; goto cleanup;
        }
        /* The legacy scalar encoder still owns an unmetered temporary here. */
        tstr encoded = tstr_utf8_from_cp((uint32_t)cp);
        if (encoded == NULL) { status = JINJA_CMETA_ERR_OUT_OF_MEMORY; goto cleanup; }
        const int written = jinja_string_write(encoded, tstr_len(encoded), &scratch);
        tstr_free(encoded);
        if (written != 0) { status = provider->shared.status; goto cleanup; }
      }
    } else {
      JINJA_CMETA_FORMAT_TEXT text = {.output = &scratch,
          .escape = spec->safe && (spec->conversion != 's' || !jinja_value_is_safe(value)),
          .ascii = spec->conversion == 'a'};
      if (spec->conversion == 's') {
        JINJA_CMETA_VALUE string;
        status = jinja_string_value(provider, value, &string);
        if (status != JINJA_CMETA_OK) goto cleanup;
        if (!text.escape) content = string.string;
        else if (jinja_format_text_write(string.string.data, string.string.len, &text) != 0) status = provider->shared.status;
      } else status = jinja_dump_value_repr(provider, value, 0u, jinja_format_text_write, &text);
      if (status != JINJA_CMETA_OK) goto cleanup;
    }
    if (scratch.bytes.bytes != NULL) content = vstr_from_buf(jinja_cmeta_text_data(&scratch.bytes), jinja_cmeta_text_length(&scratch.bytes));
    if (spec->precision >= 0 && spec->conversion != 'c') content = vstr_utf8_sub(content, 0u, (size_t)spec->precision);
  } else {
    JINJA_CMETA_SCALAR number;
    status = jinja_format_number(provider, spec, value, &number);
    if (status != JINJA_CMETA_OK) goto cleanup;
    int negative;
    if (strchr("diuoxX", spec->conversion) != NULL) {
      negative = number.kind == JINJA_CMETA_SCALAR_SINT && number.sint < 0;
      uint64_t magnitude = number.kind == JINJA_CMETA_SCALAR_UINT ? number.uint :
          number.kind == JINJA_CMETA_SCALAR_BOOL ? number.boolean != 0 : (uint64_t)number.sint;
      if (negative) magnitude = UINT64_C(0) - magnitude;
      const unsigned long long printable = (unsigned long long)magnitude;
      const int length = spec->conversion == 'o' ? snprintf(digits, sizeof(digits), "%llo", printable) :
          spec->conversion == 'x' ? snprintf(digits, sizeof(digits), "%llx", printable) :
          spec->conversion == 'X' ? snprintf(digits, sizeof(digits), "%llX", printable) :
          snprintf(digits, sizeof(digits), "%llu", printable);
      content = vstr_from_buf(digits, (size_t)length);
      if (spec->precision > length) zeros = (size_t)(spec->precision - length);
    } else {
      double floating = number.kind == JINJA_CMETA_SCALAR_FLOAT ? number.floating :
          number.kind == JINJA_CMETA_SCALAR_SINT ? (double)number.sint :
          number.kind == JINJA_CMETA_SCALAR_UINT ? (double)number.uint : (double)(number.boolean != 0);
      const int precision = spec->precision < 0 ? FORMAT_DEFAULT_PRECISION : spec->precision;
      if ((size_t)precision > provider->shared.semantics.max_string_bytes) { status = JINJA_CMETA_ERR_CAPACITY; goto cleanup; }
      int length = jinja_float_format_spec(floating, spec->conversion, spec->alternate, precision, NULL, 0u);
      if (length < 0) { status = JINJA_CMETA_ERR_RENDER; goto cleanup; }
      if (!jinja_string_bytes_fit(provider, (size_t)length) ||
          !jinja_cmeta_string_append_fits(0u, (size_t)length, SIZE_MAX)) {
        status = JINJA_CMETA_ERR_CAPACITY; goto cleanup;
      }
      status = jinja_cmeta_text_init(&scratch.bytes, provider->shared.memory);
      if (status == JINJA_CMETA_OK)
        status = jinja_cmeta_text_resize(&scratch.bytes, (size_t)length);
      if (status != JINJA_CMETA_OK) goto cleanup;
      provider->shared.pending_string_bytes += (size_t)length;
      if (jinja_float_format_spec(floating, spec->conversion, spec->alternate, precision,
          jinja_cmeta_text_mutable(&scratch.bytes), (size_t)length + 1u) < 0) { status = JINJA_CMETA_ERR_RENDER; goto cleanup; }
      negative = jinja_cmeta_text_data(&scratch.bytes)[0] == '-';
      content = vstr_from_buf(jinja_cmeta_text_data(&scratch.bytes) + negative, (size_t)length - (size_t)negative);
    }
    if (negative || spec->sign != 0) prefix[prefix_length++] = negative ? '-' : spec->sign;
    if (spec->alternate && strchr("oxX", spec->conversion) != NULL) {
      prefix[prefix_length++] = '0';
      prefix[prefix_length++] = spec->conversion;
    }
  }
  size_t characters = numeric ? content.len : vstr_utf8_len(content);
  if (characters == SIZE_MAX) { status = JINJA_CMETA_ERR_METADATA; goto cleanup; }
  const size_t length = prefix_length + zeros + characters;
  const size_t padding = spec->width > length ? spec->width - length : 0u;
  if (!spec->left && (!numeric || !spec->zero)) status = jinja_format_padding(output, ' ', padding);
  if (status == JINJA_CMETA_OK && jinja_string_write(prefix, prefix_length, output) != 0) status = provider->shared.status;
  if (status == JINJA_CMETA_OK)
    status = jinja_format_padding(output, '0', zeros + (numeric && spec->zero && !spec->left ? padding : 0u));
  if (status == JINJA_CMETA_OK && jinja_string_write(content.data, content.len, output) != 0) status = provider->shared.status;
  if (status == JINJA_CMETA_OK && spec->left) status = jinja_format_padding(output, ' ', padding);
cleanup:
  provider->shared.pending_string_bytes -= jinja_cmeta_text_length(&scratch.bytes);
  jinja_cmeta_text_destroy(&scratch.bytes);
  return status;
}

JINJA_CMETA_STATUS jinja_format_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *format, const JINJA_CMETA_VALUE *arguments, JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_VALUE string;
  JINJA_CMETA_STATUS status = jinja_string_value(provider, format, &string);
  if (status != JINJA_CMETA_OK) return status;
  const vstr text = string.string;
  JINJA_CMETA_STRING_OUTPUT output = {.provider = provider};
  size_t start = 0u, argument = 0u;
  for (size_t cursor = 0u; cursor < text.len && status == JINJA_CMETA_OK;) {
    if (text.data[cursor++] != '%') continue;
    if (jinja_string_write(text.data + start, cursor - start - 1u, &output) != 0) { status = provider->shared.status; break; }
    if (cursor < text.len && text.data[cursor] == '%') {
      if (jinja_string_write("%", 1u, &output) != 0) { status = provider->shared.status; break; }
      start = ++cursor;
      continue;
    }
    JINJA_TEXT_FORMAT field;
    if (!jinja_text_format(text, &cursor, &field)) { status = JINJA_CMETA_ERR_RENDER; break; }
    JINJA_CMETA_FORMAT_SPEC spec = {.precision = -1, .conversion = field.conversion, .safe = string.string_safe};
    spec.left = vstr_find_char(field.flags, '-') != SIZE_MAX;
    spec.zero = vstr_find_char(field.flags, '0') != SIZE_MAX;
    spec.alternate = vstr_find_char(field.flags, '#') != SIZE_MAX;
    spec.sign = vstr_find_char(field.flags, '+') != SIZE_MAX ? '+' :
        vstr_find_char(field.flags, ' ') != SIZE_MAX ? ' ' : 0;
    const int star = (field.width.len != 0u && field.width.data[0] == '*') ||
        (field.precision.len != 0u && field.precision.data[0] == '*');
    if (star && (spec.safe || field.key.data != NULL)) { status = JINJA_CMETA_ERR_RENDER; break; }
    int64_t width = 0, precision = 0;
    status = jinja_format_dimension(provider, field.width, arguments, &argument, &width);
    if (status == JINJA_CMETA_OK) status = jinja_format_dimension(provider, field.precision, arguments, &argument, &precision);
    if (status != JINJA_CMETA_OK) break;
    if (width < -INT_MAX || width > INT_MAX || precision > INT_MAX) { status = JINJA_CMETA_ERR_CAPACITY; break; }
    spec.left |= width < 0;
    spec.width = (size_t)(width < 0 ? -width : width);
    if (field.precision.data != NULL) spec.precision = precision < 0 ? 0 : (int)precision;
    JINJA_CMETA_VALUE value;
    if (field.key.data != NULL) {
      JINJA_CMETA_VALUE key = {.kind = JINJA_CMETA_VALUE_STRING, .string = field.key};
      int found;
      status = jinja_dict_lookup(&provider->shared.semantics, arguments, &key, 0u, &value, &found);
      if (status == JINJA_CMETA_OK && !found) status = JINJA_CMETA_ERR_RENDER;
      argument = 1u;
    } else status = jinja_format_next(arguments, &argument, &value);
    if (status == JINJA_CMETA_OK) status = jinja_format_field(&output, &spec, &value);
    start = cursor;
  }
  /* Non-tuple subscriptable arguments can remain unused, e.g. "%%" % []. */
  if (status == JINJA_CMETA_OK && arguments->kind != JINJA_CMETA_VALUE_DICT &&
      arguments->kind != JINJA_CMETA_VALUE_LIST && arguments->kind != JINJA_CMETA_VALUE_RANGE &&
      argument != (arguments->kind == JINJA_CMETA_VALUE_TUPLE ? arguments->collection_item_count : 1u))
    status = JINJA_CMETA_ERR_RENDER;
  if (status == JINJA_CMETA_OK && start < text.len &&
      jinja_string_write(text.data + start, text.len - start, &output) != 0) status = provider->shared.status;
  status = jinja_string_finish(&output, status, result);
  if (status == JINJA_CMETA_OK) result->string_safe = string.string_safe;
  return status;
}

static JINJA_CMETA_STATUS jinja_url_quote(JINJA_CMETA_STRING_OUTPUT *output,
    JINJA_CMETA_VALUE *value, int query) {
  static const char hex[] = "0123456789ABCDEF";
  JINJA_CMETA_VALUE string;
  JINJA_CMETA_STATUS status = jinja_string_value(output->provider, value, &string);
  if (status != JINJA_CMETA_OK) return status;
  const vstr text = string.string;
  if (text.len > output->provider->shared.semantics.max_string_bytes) return JINJA_CMETA_ERR_CAPACITY;
  if (vstr_utf8_invalid_offset(text) != SIZE_MAX) return JINJA_CMETA_ERR_METADATA;
  size_t start = 0u;
  for (size_t i = 0u; i < text.len; ++i) {
    unsigned char c = (unsigned char)text.data[i];
    if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
        c == '-' || c == '_' || c == '.' || c == '~' || (!query && c == '/')) continue;
    if (i != start && jinja_string_write(text.data + start, i - start, output) != 0)
      return output->provider->shared.status;
    char encoded[] = {'%', hex[c >> 4u], hex[c & 0x0fu]};
    const int space = query && c == ' ';
    if (jinja_string_write(space ? "+" : encoded, space ? 1u : sizeof(encoded), output) != 0)
      return output->provider->shared.status;
    start = i + 1u;
  }
  if (start != text.len && jinja_string_write(text.data + start, text.len - start, output) != 0)
    return output->provider->shared.status;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_urlencode_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, JINJA_CMETA_VALUE *result) {
  enum { PAIR_SIZE = 2, PAIR_LOOKAHEAD = PAIR_SIZE + 1 };
  JINJA_CMETA_STRING_OUTPUT output = {.provider = provider};
  int iterable;
  JINJA_CMETA_STATUS status = jinja_value_test(provider, operand, JINJA_CMETA_TEST_ITERABLE, &iterable);
  if (status != JINJA_CMETA_OK) return status;
  if (jinja_value_is_string(operand) || !iterable) {
    status = jinja_url_quote(&output, operand, 0);
  } else {
    JINJA_CMETA_ITERATION source = {.input = *operand, .max_items = provider->shared.semantics.node_capacity};
    if (operand->kind == JINJA_CMETA_VALUE_DICT)
      status = jinja_create_iterator(provider, operand, JINJA_CMETA_ITERATOR_ITEMS, &source.input);
    while (status == JINJA_CMETA_OK) {
      JINJA_CMETA_VALUE item, parts[PAIR_LOOKAHEAD];
      int present;
      status = jinja_iteration_next(provider, &source, &item, &present);
      if (status != JINJA_CMETA_OK || !present) break;
      JINJA_CMETA_ITERATION pair = {.input = item, .max_items = PAIR_LOOKAHEAD};
      for (size_t i = 0u; i < PAIR_LOOKAHEAD; ++i) {
        status = jinja_iteration_next(provider, &pair, &parts[i], &present);
        if (status != JINJA_CMETA_OK) break;
        if (present != (i < PAIR_SIZE)) { status = JINJA_CMETA_ERR_RENDER; break; }
      }
      if (status != JINJA_CMETA_OK) break;
      if (source.position > 1u && jinja_string_write("&", 1u, &output) != 0) {
        status = provider->shared.status;
        break;
      }
      status = jinja_url_quote(&output, &parts[0], 1);
      if (status == JINJA_CMETA_OK && jinja_string_write("=", 1u, &output) != 0) status = provider->shared.status;
      if (status == JINJA_CMETA_OK) status = jinja_url_quote(&output, &parts[1], 1);
    }
  }
  return jinja_string_finish(&output, status, result);
}

static JINJA_CMETA_STATUS jinja_xmlattr_string(JINJA_CMETA_STRING_OUTPUT *output,
    JINJA_CMETA_VALUE *value) {
  JINJA_CMETA_VALUE string;
  JINJA_CMETA_STATUS status = jinja_string_value(output->provider, value, &string);
  if (status != JINJA_CMETA_OK) return status;
  int written = string.string_safe
      ? jinja_string_write(string.string.data, string.string.len, output)
      : jinja_html_write(string.string.data, string.string.len, jinja_string_write, output);
  return written == 0 ? JINJA_CMETA_OK : output->provider->shared.status;
}

static JINJA_CMETA_STATUS jinja_xmlattr_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, const JINJA_CMETA_VALUE *autospace, JINJA_CMETA_VALUE *result) {
  if (operand->kind != JINJA_CMETA_VALUE_DICT) return JINJA_CMETA_ERR_RENDER;
  JINJA_CMETA_STRING_OUTPUT output = {.provider = provider};
  JINJA_CMETA_ITERATION source = {.max_items = provider->shared.semantics.node_capacity};
  JINJA_CMETA_STATUS status = jinja_create_iterator(provider, operand,
      JINJA_CMETA_ITERATOR_ITEMS, &source.input);
  int space = 0;
  while (status == JINJA_CMETA_OK) {
    JINJA_CMETA_VALUE pair, key, value, name;
    int present;
    status = jinja_iteration_next(provider, &source, &pair, &present);
    if (status != JINJA_CMETA_OK || !present) break;
    key = pair.collection_values[0];
    value = pair.collection_values[1];
    if (value.kind == JINJA_CMETA_VALUE_NONE || value.kind == JINJA_CMETA_VALUE_UNDEFINED) continue;
    if (!jinja_value_is_string(&key)) { status = JINJA_CMETA_ERR_RENDER; break; }
    status = jinja_string_value(provider, &key, &name);
    if (status != JINJA_CMETA_OK) break;
    /* The upstream attribute-name check is ASCII, not Unicode whitespace. */
    for (size_t i = 0u; i < name.string.len; ++i) {
      const unsigned char c = (unsigned char)name.string.data[i];
      if (c == ' ' || (c >= '\t' && c <= '\r') || c == '/' || c == '>' || c == '=') {
        status = JINJA_CMETA_ERR_RENDER;
        break;
      }
    }
    if (status != JINJA_CMETA_OK) break;
    if (space && jinja_string_write(" ", 1u, &output) != 0) { status = provider->shared.status; break; }
    status = jinja_xmlattr_string(&output, &name);
    if (status == JINJA_CMETA_OK && jinja_string_write("=\"", 2u, &output) != 0) status = provider->shared.status;
    if (status == JINJA_CMETA_OK) status = jinja_xmlattr_string(&output, &value);
    if (status == JINJA_CMETA_OK && jinja_string_write("\"", 1u, &output) != 0) status = provider->shared.status;
    space = 1;
  }
  /* Truth testing a loop may execute filter macros, so it follows all value conversions. */
  int prefix = 1;
  if (status == JINJA_CMETA_OK && autospace != NULL)
    status = jinja_value_truthy(provider, autospace, &prefix);
  const size_t size = jinja_cmeta_text_length(&output.bytes);
  if (status == JINJA_CMETA_OK && prefix && size != 0u) {
    if (jinja_string_write(" ", 1u, &output) != 0) status = provider->shared.status;
    else {
      memmove(jinja_cmeta_text_mutable(&output.bytes) + 1u, jinja_cmeta_text_data(&output.bytes), size);
      jinja_cmeta_text_mutable(&output.bytes)[0] = ' ';
    }
  }
  status = jinja_string_finish(&output, status, result);
  if (status == JINJA_CMETA_OK) result->string_safe = provider->autoescape;
  return status;
}

typedef struct JINJA_CMETA_WORDWRAP {
  size_t width;
  int integral_width;
  int chunk_hyphens;
  JINJA_CMETA_VALUE separator;
  const JINJA_CMETA_VALUE *break_long_words;
  const JINJA_CMETA_VALUE *break_on_hyphens;
} JINJA_CMETA_WORDWRAP;

static JINJA_CMETA_STATUS jinja_wordwrap_paragraph(JINJA_CMETA_STRING_OUTPUT *output,
    vstr paragraph, const JINJA_CMETA_WORDWRAP *wrap) {
  JINJA_CMETA_PROVIDER *provider = output->provider;
  JINJA_TEXT_WRAP_SCAN scan = {.input = paragraph, .hyphens = wrap->chunk_hyphens};
  JINJA_TEXT_CHUNK chunk;
  int present = jinja_text_wrap_next(&scan, &chunk), emitted = 0;
  while (present) {
    if (emitted && chunk.content_end == 0u) present = jinja_text_wrap_next(&scan, &chunk);
    if (!present) break;
    const char *begin = chunk.text.data, *end = begin, *last = begin;
    size_t used = 0u, chunks = 0u;
    int blank = 0;
    while (present && chunk.characters <= wrap->width - used) {
      last = chunk.text.data;
      end = last + chunk.text.len;
      blank = chunk.content_end == 0u;
      used += chunk.characters;
      ++chunks;
      present = jinja_text_wrap_next(&scan, &chunk);
    }
    if (present && chunk.characters > wrap->width) {
      int split = 1, hyphens = 1;
      JINJA_CMETA_STATUS status = JINJA_CMETA_OK;
      if (wrap->break_long_words != NULL)
        status = jinja_value_truthy(provider, wrap->break_long_words, &split);
      if (status != JINJA_CMETA_OK) return status;
      if (split) {
        if (!wrap->integral_width && wrap->width != 0u) return JINJA_CMETA_ERR_RENDER;
        if (wrap->break_on_hyphens != NULL)
          status = jinja_value_truthy(provider, wrap->break_on_hyphens, &hyphens);
        if (status != JINJA_CMETA_OK) return status;
        /* A positive fractional width below one uses textwrap's one-character step. */
        const size_t available = wrap->width == 0u ? 1u : wrap->width - used;
        JINJA_TEXT_CHUNK prefix = jinja_text_wrap_split(&chunk, available, hyphens);
        last = prefix.text.data;
        end = last + prefix.text.len;
        blank = prefix.content_end == 0u;
        ++chunks;
      } else if (chunks == 0u) {
        last = chunk.text.data;
        end = last + chunk.text.len;
        blank = chunk.content_end == 0u;
        ++chunks;
        present = jinja_text_wrap_next(&scan, &chunk);
      }
    }
    /* textwrap removes one final blank chunk, not all trailing whitespace. */
    if (chunks != 0u && blank) { end = last; --chunks; }
    if (chunks == 0u) continue;
    if (emitted && jinja_string_write(wrap->separator.string.data,
        wrap->separator.string.len, output) != 0) return provider->shared.status;
    size_t bytes = (size_t)(end - begin);
    if ((wrap->separator.string_safe
          ? jinja_html_write(begin, bytes, jinja_string_write, output)
          : jinja_string_write(begin, bytes, output)) != 0) return provider->shared.status;
    emitted = 1;
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_wordwrap_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, const JINJA_CMETA_VALUE *const parameters[], JINJA_CMETA_VALUE *result) {
  enum { WIDTH, BREAK_LONG_WORDS, WRAPSTRING, BREAK_ON_HYPHENS, DEFAULT_WIDTH = 79 };
  JINJA_CMETA_VALUE string;
  if (!jinja_value_is_string(operand)) return JINJA_CMETA_ERR_RENDER;
  JINJA_CMETA_STATUS status = jinja_string_value(provider, operand, &string);
  if (status != JINJA_CMETA_OK) return status;
  JINJA_CMETA_WORDWRAP wrap = {.width = DEFAULT_WIDTH, .integral_width = 1, .chunk_hyphens = 1,
      .separator = {.kind = JINJA_CMETA_VALUE_STRING, .string = vstr_from_cstr(provider->instance->templ->newline_sequence)},
      .break_long_words = parameters[BREAK_LONG_WORDS], .break_on_hyphens = parameters[BREAK_ON_HYPHENS]};
  if (parameters[WRAPSTRING] != NULL && parameters[WRAPSTRING]->kind != JINJA_CMETA_VALUE_NONE) {
    JINJA_CMETA_VALUE separator = *parameters[WRAPSTRING];
    if (!jinja_value_is_string(&separator)) return JINJA_CMETA_ERR_RENDER;
    status = jinja_string_value(provider, &separator, &wrap.separator);
    if (status != JINJA_CMETA_OK) return status;
  }
  /* Empty input has no paragraphs, so width and break policies are never used. */
  if (string.string.len != 0u && parameters[WIDTH] != NULL) {
    JINJA_CMETA_NUMBER width;
    status = jinja_number_from_value(provider->shared.semantics.max_string_bytes, parameters[WIDTH], &width);
    if (status != JINJA_CMETA_OK) return status;
    wrap.integral_width = width.kind == JINJA_CMETA_NUMBER_INTEGER;
    if (wrap.integral_width) {
      if (width.integer <= 0) return JINJA_CMETA_ERR_RENDER;
      wrap.width = (uint64_t)width.integer > SIZE_MAX ? SIZE_MAX : (size_t)width.integer;
    } else {
      if (!(width.floating > 0.0)) return JINJA_CMETA_ERR_RENDER;
      wrap.width = width.floating >= (double)SIZE_MAX ? SIZE_MAX : (size_t)width.floating;
    }
  }
  if (string.string.len != 0u && wrap.break_on_hyphens != NULL) {
    status = jinja_value_test(provider, wrap.break_on_hyphens, JINJA_CMETA_TEST_TRUE, &wrap.chunk_hyphens);
    if (status != JINJA_CMETA_OK) return status;
  }
  JINJA_CMETA_STRING_OUTPUT output = {.provider = provider};
  size_t cursor = 0u;
  while (cursor < string.string.len && status == JINJA_CMETA_OK) {
    const size_t begin = cursor;
    size_t end = cursor;
    while (cursor < string.string.len) {
      unicode_scalar scalar;
      if (unicode_utf8_next(string.string, &cursor, &scalar) != SALTS_UNICODE_OK) {
        status = JINJA_CMETA_ERR_METADATA;
        break;
      }
      if (jinja_text_linebreak(scalar.value)) {
        if (scalar.value == '\r' && cursor < string.string.len && string.string.data[cursor] == '\n') ++cursor;
        break;
      }
      end = cursor;
    }
    if (status != JINJA_CMETA_OK) break;
    if (begin != 0u && jinja_string_write(wrap.separator.string.data, wrap.separator.string.len, &output) != 0) {
      status = provider->shared.status;
      break;
    }
    status = jinja_wordwrap_paragraph(&output, vstr_from_buf(string.string.data + begin, end - begin), &wrap);
  }
  status = jinja_string_finish(&output, status, result);
  if (status == JINJA_CMETA_OK) result->string_safe = wrap.separator.string_safe;
  return status;
}


int jinja_html_write(const char *text, size_t size,
                            int (*write)(const char *, size_t, void *), void *opaque) {
  size_t start = 0u, i;
  for (i = 0u; i < size; ++i) {
    const char *entity;
    switch (text[i]) {
    case '&': entity = "&amp;"; break;
    case '<': entity = "&lt;"; break;
    case '>': entity = "&gt;"; break;
    case '\"': entity = "&#34;"; break;
    case '\'': entity = "&#39;"; break;
    default: continue;
    }
    if (i > start && write(text + start, i - start, opaque) != 0) return -1;
    if (write(entity, strlen(entity), opaque) != 0) return -1;
    start = i + 1u;
  }
  return start < size ? write(text + start, size - start, opaque) : 0;
}
