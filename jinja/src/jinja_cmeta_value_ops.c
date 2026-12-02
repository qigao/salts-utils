#include "jinja_cmeta_value_ops.h"
#include "jinja_cmeta_borrow.h"

#include <limits.h>
#include <math.h>
#include <string.h>
#include <unicode.h>

int jinja_value_is_collection(JINJA_CMETA_VALUE_KIND kind) {
  return kind == JINJA_CMETA_VALUE_LIST || kind == JINJA_CMETA_VALUE_TUPLE;
}

int jinja_value_is_safe(const JINJA_CMETA_VALUE *value) {
  return value->kind == JINJA_CMETA_VALUE_STRING && value->string_safe;
}

int jinja_expression_is_collection(JINJA_CMETA_EXPRESSION_KIND kind) {
  return kind == JINJA_CMETA_EXPRESSION_LIST || kind == JINJA_CMETA_EXPRESSION_TUPLE;
}

int jinja_value_is_container(JINJA_CMETA_VALUE_KIND kind) {
  return jinja_value_is_collection(kind) || kind == JINJA_CMETA_VALUE_DICT;
}

int jinja_expression_is_container(JINJA_CMETA_EXPRESSION_KIND kind) {
  return jinja_expression_is_collection(kind) || kind == JINJA_CMETA_EXPRESSION_DICT;
}

int jinja_value_is_string(const JINJA_CMETA_VALUE *value) {
  return value->kind == JINJA_CMETA_VALUE_STRING ||
         (value->kind == JINJA_CMETA_VALUE_BORROWED && value->borrowed.desc != NULL &&
          value->borrowed.desc->kind == CMETA_DATA_STRING);
}

int jinja_name_equal(const char *name, size_t size, const char *expected) {
  size_t expected_size;
  if ((size != 0u && name == NULL) || expected == NULL) return 0;
  expected_size = strlen(expected);
  return size == expected_size && memcmp(name, expected, size) == 0;
}

JINJA_CMETA_BORROWED_VIEW jinja_node_view(const JINJA_CMETA_NODE *node) {
  return (JINJA_CMETA_BORROWED_VIEW){.object = node->object, .desc = node->desc};
}

/* Convert semantic execution nodes once, at the boundary. A retained VALUE
 * never contains a copy of the execution node or points into its local scalar
 * storage. Borrowed CMeta data retains only the source address and descriptor. */
JINJA_CMETA_VALUE jinja_value_from_node(const JINJA_CMETA_NODE *node) {
  JINJA_CMETA_VALUE value = {.identity = node->value_identity};
  if (node->is_none) {
    value.kind = JINJA_CMETA_VALUE_NONE;
    return value;
  }
  if (node->is_undefined) {
    value.kind = JINJA_CMETA_VALUE_UNDEFINED;
    return value;
  }
  if (node->is_missing) {
    value.kind = JINJA_CMETA_VALUE_MISSING;
    return value;
  }
  if (node->is_loop_object) {
    value.kind = JINJA_CMETA_VALUE_LOOP;
    value.loop = node->loop_receiver;
    return value;
  }
  switch (node->expression_kind) {
  case JINJA_CMETA_EXPRESSION_SELF:
  case JINJA_CMETA_EXPRESSION_MODULE:
    value.kind = node->expression_kind == JINJA_CMETA_EXPRESSION_MODULE
        ? JINJA_CMETA_VALUE_MODULE : JINJA_CMETA_VALUE_TEMPLATE;
    value.template_context = node->template_context;
    value.instance = node->instance;
    break;
  case JINJA_CMETA_EXPRESSION_CALL:
    value.kind = JINJA_CMETA_VALUE_CALLABLE;
    value.callable = node->callable;
    break;
  case JINJA_CMETA_EXPRESSION_NAMESPACE:
    value.kind = JINJA_CMETA_VALUE_NAMESPACE;
    value.namespace_dict = node->namespace_dict;
    break;
  case JINJA_CMETA_EXPRESSION_CYCLER:
  case JINJA_CMETA_EXPRESSION_JOINER:
    value.kind = node->expression_kind == JINJA_CMETA_EXPRESSION_CYCLER
        ? JINJA_CMETA_VALUE_CYCLER : JINJA_CMETA_VALUE_JOINER;
    value.helper = node->helper;
    break;
  case JINJA_CMETA_EXPRESSION_ITEMS:
    value.kind = JINJA_CMETA_VALUE_ITERATOR;
    value.iterator = node->iterator;
    break;
  case JINJA_CMETA_EXPRESSION_RANGE:
    value.kind = JINJA_CMETA_VALUE_RANGE;
    value.range = node->range;
    break;
  case JINJA_CMETA_EXPRESSION_BOOL:
    value.kind = JINJA_CMETA_VALUE_BOOL;
    value.boolean = node->owned_bool;
    break;
  case JINJA_CMETA_EXPRESSION_INTEGER:
    value.kind = JINJA_CMETA_VALUE_INTEGER;
    value.integer = node->owned_integer;
    break;
  case JINJA_CMETA_EXPRESSION_FLOAT:
    value.kind = JINJA_CMETA_VALUE_FLOAT;
    value.floating = node->owned_float;
    break;
  case JINJA_CMETA_EXPRESSION_STRING:
    value.kind = JINJA_CMETA_VALUE_STRING;
    value.string = node->owned_string;
    value.string_safe = node->string_safe;
    break;
  case JINJA_CMETA_EXPRESSION_LIST:
  case JINJA_CMETA_EXPRESSION_TUPLE:
  case JINJA_CMETA_EXPRESSION_DICT:
    value.kind = node->expression_kind == JINJA_CMETA_EXPRESSION_LIST
        ? JINJA_CMETA_VALUE_LIST : node->expression_kind == JINJA_CMETA_EXPRESSION_TUPLE
        ? JINJA_CMETA_VALUE_TUPLE : JINJA_CMETA_VALUE_DICT;
    value.collection_item_count = node->collection_item_count;
    value.collection_values = node->collection_values;
    break;
  default:
    value.kind = JINJA_CMETA_VALUE_BORROWED;
    value.borrowed = jinja_node_view(node);
    break;
  }
  return value;
}

int jinja_identity_equal(const JINJA_CMETA_IDENTITY *left,
    const JINJA_CMETA_IDENTITY *right) {
  if (left->serial != 0u) return left->serial == right->serial;
  return left->source != NULL && left->source == right->source &&
      (left->type == right->type ||
       (left->type != NULL && right->type != NULL &&
        cmeta_data_desc_equal(left->type, right->type)));
}

JINJA_CMETA_STATUS jinja_scalar_from_value(size_t max_string_bytes,
                                                  const JINJA_CMETA_VALUE *value,
                                                  JINJA_CMETA_SCALAR *scalar) {
  if (value == NULL || scalar == NULL) return JINJA_CMETA_ERR_RENDER;
  *scalar = (JINJA_CMETA_SCALAR){0};
  switch (value->kind) {
  case JINJA_CMETA_VALUE_UNDEFINED:
    scalar->kind = JINJA_CMETA_SCALAR_UNDEFINED;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_NONE:
    scalar->kind = JINJA_CMETA_SCALAR_NONE;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_BOOL:
    scalar->kind = JINJA_CMETA_SCALAR_BOOL;
    scalar->boolean = value->boolean;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_INTEGER:
    scalar->kind = JINJA_CMETA_SCALAR_SINT;
    scalar->sint = value->integer;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_FLOAT:
    scalar->kind = JINJA_CMETA_SCALAR_FLOAT;
    scalar->floating = value->floating;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_STRING:
    if (!vstr_is_valid(value->string)) return JINJA_CMETA_ERR_RENDER;
    scalar->kind = JINJA_CMETA_SCALAR_STRING;
    scalar->data = (const unsigned char *)value->string.data;
    scalar->size = value->string.len;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_BORROWED:
    return jinja_scalar_from_borrowed(max_string_bytes, value->borrowed, scalar);
  case JINJA_CMETA_VALUE_LIST:
  case JINJA_CMETA_VALUE_TUPLE:
  case JINJA_CMETA_VALUE_DICT:
    return JINJA_CMETA_ERR_RENDER;
  case JINJA_CMETA_VALUE_RANGE:
  case JINJA_CMETA_VALUE_ITERATOR:
  case JINJA_CMETA_VALUE_NAMESPACE:
  case JINJA_CMETA_VALUE_CYCLER:
  case JINJA_CMETA_VALUE_JOINER:
  case JINJA_CMETA_VALUE_MODULE:
  case JINJA_CMETA_VALUE_TEMPLATE:
  case JINJA_CMETA_VALUE_CALLABLE:
  case JINJA_CMETA_VALUE_LOOP:
  case JINJA_CMETA_VALUE_MISSING:
    return JINJA_CMETA_ERR_RENDER;
  }
  return JINJA_CMETA_ERR_RENDER;
}

JINJA_CMETA_STATUS jinja_number_from_value(size_t max_string_bytes,
                                                  const JINJA_CMETA_VALUE *value,
                                                  JINJA_CMETA_NUMBER *number) {
  JINJA_CMETA_SCALAR scalar;
  JINJA_CMETA_STATUS status;

  if (value == NULL || number == NULL) return JINJA_CMETA_ERR_RENDER;
  *number = (JINJA_CMETA_NUMBER){0};
  status = jinja_scalar_from_value(max_string_bytes, value, &scalar);
  if (status != JINJA_CMETA_OK) return status;
  switch (scalar.kind) {
  case JINJA_CMETA_SCALAR_BOOL:
    number->kind = JINJA_CMETA_NUMBER_INTEGER;
    number->integer = scalar.boolean ? INT64_C(1) : INT64_C(0);
    return JINJA_CMETA_OK;
  case JINJA_CMETA_SCALAR_SINT:
    number->kind = JINJA_CMETA_NUMBER_INTEGER;
    number->integer = scalar.sint;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_SCALAR_UINT:
    if (scalar.uint > (uint64_t)INT64_MAX) return JINJA_CMETA_ERR_CAPACITY;
    number->kind = JINJA_CMETA_NUMBER_INTEGER;
    number->integer = (int64_t)scalar.uint;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_SCALAR_FLOAT:
    number->kind = JINJA_CMETA_NUMBER_FLOAT;
    number->floating = scalar.floating;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_SCALAR_UNDEFINED:
  case JINJA_CMETA_SCALAR_NONE:
  case JINJA_CMETA_SCALAR_STRING:
    return JINJA_CMETA_ERR_RENDER;
  }
  return JINJA_CMETA_ERR_RENDER;
}

JINJA_CMETA_STATUS jinja_lookup_integer_key(size_t max_string_bytes,
                                                   const JINJA_CMETA_VALUE *key, int64_t *index,
                                                   int *valid) {
  JINJA_CMETA_SCALAR scalar;
  JINJA_CMETA_STATUS status;

  if (key == NULL || index == NULL || valid == NULL)
    return JINJA_CMETA_ERR_RENDER;
  *valid = 0;
  switch (key->kind) {
  case JINJA_CMETA_VALUE_BOOL:
    *index = key->boolean ? INT64_C(1) : INT64_C(0);
    *valid = 1;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_INTEGER:
    *index = key->integer;
    *valid = 1;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_BORROWED:
    if (key->borrowed.object == NULL || !cmeta_data_desc_valid(key->borrowed.desc))
      return JINJA_CMETA_ERR_METADATA;
    if (key->borrowed.desc->kind != CMETA_DATA_BOOL && key->borrowed.desc->kind != CMETA_DATA_SINT &&
        key->borrowed.desc->kind != CMETA_DATA_UINT)
      return JINJA_CMETA_OK;
    status = jinja_scalar_from_borrowed(max_string_bytes, key->borrowed, &scalar);
    if (status != JINJA_CMETA_OK) return status;
    if (scalar.kind == JINJA_CMETA_SCALAR_BOOL) {
      *index = scalar.boolean ? INT64_C(1) : INT64_C(0);
    } else if (scalar.kind == JINJA_CMETA_SCALAR_SINT) {
      *index = scalar.sint;
    } else if (scalar.kind == JINJA_CMETA_SCALAR_UINT) {
      if (scalar.uint > (uint64_t)INT64_MAX) return JINJA_CMETA_OK;
      *index = (int64_t)scalar.uint;
    } else {
      return JINJA_CMETA_ERR_METADATA;
    }
    *valid = 1;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_UNDEFINED:
  case JINJA_CMETA_VALUE_NONE:
  case JINJA_CMETA_VALUE_FLOAT:
  case JINJA_CMETA_VALUE_STRING:
  case JINJA_CMETA_VALUE_LIST:
  case JINJA_CMETA_VALUE_TUPLE:
  case JINJA_CMETA_VALUE_DICT:
  case JINJA_CMETA_VALUE_RANGE:
  case JINJA_CMETA_VALUE_ITERATOR:
  case JINJA_CMETA_VALUE_NAMESPACE:
  case JINJA_CMETA_VALUE_CYCLER:
  case JINJA_CMETA_VALUE_JOINER:
  case JINJA_CMETA_VALUE_CALLABLE:
  case JINJA_CMETA_VALUE_LOOP:
  case JINJA_CMETA_VALUE_MISSING:
  case JINJA_CMETA_VALUE_MODULE:
  case JINJA_CMETA_VALUE_TEMPLATE:
    return JINJA_CMETA_OK;
  }
  return JINJA_CMETA_ERR_RENDER;
}

JINJA_CMETA_STATUS jinja_lookup_string_key(size_t max_string_bytes,
                                                  const JINJA_CMETA_VALUE *key, vstr *name,
                                                  int *valid) {
  JINJA_CMETA_SCALAR scalar;
  JINJA_CMETA_STATUS status;

  if (key == NULL || name == NULL || valid == NULL)
    return JINJA_CMETA_ERR_RENDER;
  *valid = 0;
  if (key->kind == JINJA_CMETA_VALUE_STRING) {
    if (!vstr_is_valid(key->string)) return JINJA_CMETA_ERR_RENDER;
    *name = key->string;
    *valid = 1;
    return JINJA_CMETA_OK;
  }
  if (key->kind != JINJA_CMETA_VALUE_BORROWED) return JINJA_CMETA_OK;
  if (key->borrowed.object == NULL || !cmeta_data_desc_valid(key->borrowed.desc))
    return JINJA_CMETA_ERR_METADATA;
  if (key->borrowed.desc->kind != CMETA_DATA_STRING) return JINJA_CMETA_OK;
  status = jinja_scalar_from_borrowed(max_string_bytes, key->borrowed, &scalar);
  if (status != JINJA_CMETA_OK) return status;
  if (scalar.kind != JINJA_CMETA_SCALAR_STRING) return JINJA_CMETA_ERR_METADATA;
  *name = vstr_from_buf((const char *)scalar.data, scalar.size);
  *valid = 1;
  return JINJA_CMETA_OK;
}

int jinja_normalize_lookup_index(int64_t index, size_t count, size_t *normalized) {
  uint64_t magnitude;

  if (normalized == NULL) return 0;
  if (index >= 0) {
    if ((uint64_t)index >= (uint64_t)count) return 0;
    *normalized = (size_t)index;
    return 1;
  }
  magnitude = (uint64_t)(-(index + INT64_C(1))) + UINT64_C(1);
  if (magnitude > (uint64_t)count) return 0;
  *normalized = count - (size_t)magnitude;
  return 1;
}

JINJA_CMETA_STATUS jinja_utf8_scalar_lookup(vstr input, int64_t index, vstr *result,
                                                   int *found) {
  unicode_scalar scalar;
  unicode_status unicode_status;
  size_t cursor = 0u;
  size_t scalar_count = 0u;
  size_t target;

  if (result == NULL || found == NULL || !vstr_is_valid(input)) return JINJA_CMETA_ERR_RENDER;
  *found = 0;
  while (cursor < input.len) {
    unicode_status = unicode_utf8_next(input, &cursor, &scalar);
    if (unicode_status != SALTS_UNICODE_OK) return JINJA_CMETA_ERR_METADATA;
    if (scalar_count == SIZE_MAX) return JINJA_CMETA_ERR_CAPACITY;
    ++scalar_count;
  }
  if (!jinja_normalize_lookup_index(index, scalar_count, &target)) return JINJA_CMETA_OK;

  cursor = 0u;
  scalar_count = 0u;
  while (cursor < input.len) {
    unicode_status = unicode_utf8_next(input, &cursor, &scalar);
    if (unicode_status != SALTS_UNICODE_OK) return JINJA_CMETA_ERR_METADATA;
    if (scalar_count == target) {
      *result = vstr_from_buf(input.data + scalar.byte_offset, scalar.byte_length);
      *found = 1;
      return JINJA_CMETA_OK;
    }
    ++scalar_count;
  }
  return JINJA_CMETA_ERR_METADATA;
}

/* Unsigned arithmetic covers the full signed interval without signed overflow. */
int64_t jinja_range_item(const JINJA_CMETA_RANGE *range, uint64_t index) {
  uint64_t bits = (uint64_t)range->start + index * (uint64_t)range->step;
  if (bits <= (uint64_t)INT64_MAX) return (int64_t)bits;
  return INT64_MIN + (int64_t)(bits - ((uint64_t)INT64_MAX + UINT64_C(1)));
}

const int64_t *jinja_range_property(const JINJA_CMETA_RANGE *range, const char *name,
                                           size_t size) {
  if (jinja_name_equal(name, size, "start")) return &range->start;
  if (jinja_name_equal(name, size, "stop")) return &range->stop;
  if (jinja_name_equal(name, size, "step")) return &range->step;
  return NULL;
}

int jinja_range_named_value(const JINJA_CMETA_RANGE *range, vstr name, JINJA_CMETA_VALUE *value) {
  const int64_t *property = jinja_range_property(range, name.data, name.len);
  if (property != NULL) {
    *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_INTEGER, .integer = *property};
    return 1;
  }
  JINJA_CMETA_EXPRESSION_KIND method;
  if (jinja_name_equal(name.data, name.len, "count")) method = JINJA_CMETA_EXPRESSION_RANGE_COUNT;
  else if (jinja_name_equal(name.data, name.len, "index")) method = JINJA_CMETA_EXPRESSION_RANGE_INDEX;
  else return 0;
  *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_CALLABLE, .callable = {.kind = method, .range = *range}};
  return 1;
}

JINJA_CMETA_STATUS jinja_range_find(size_t max_string_bytes,
                                           const JINJA_CMETA_RANGE *range,
                                           const JINJA_CMETA_VALUE *needle, int *found,
                                           uint64_t *position) {
  JINJA_CMETA_SCALAR left;
  JINJA_CMETA_STATUS status;
  int64_t number;
  uint64_t distance;
  uint64_t stride;
  if (range == NULL || needle == NULL || found == NULL || position == NULL ||
      range->step == 0)
    return JINJA_CMETA_ERR_RENDER;
  *found = 0;
  *position = 0u;
  if (range->count == 0u || jinja_value_is_container(needle->kind) ||
      needle->kind == JINJA_CMETA_VALUE_RANGE || needle->kind == JINJA_CMETA_VALUE_ITERATOR)
    return JINJA_CMETA_OK;
  if (needle->kind == JINJA_CMETA_VALUE_BORROWED) {
    const cmeta_data_desc *desc = needle->borrowed.desc;
    if (!cmeta_data_desc_valid(desc) || needle->borrowed.object == NULL)
      return JINJA_CMETA_ERR_METADATA;
    if (desc->kind != CMETA_DATA_BOOL && desc->kind != CMETA_DATA_SINT &&
        desc->kind != CMETA_DATA_UINT && desc->kind != CMETA_DATA_FLOAT &&
        desc->kind != CMETA_DATA_STRING && desc->kind != CMETA_DATA_BYTES)
      return JINJA_CMETA_OK;
  }
  status = jinja_scalar_from_value(max_string_bytes, needle, &left);
  if (status != JINJA_CMETA_OK) return status;
  if (left.kind == JINJA_CMETA_SCALAR_BOOL) number = left.boolean ? 1 : 0;
  else if (left.kind == JINJA_CMETA_SCALAR_SINT) number = left.sint;
  else if (left.kind == JINJA_CMETA_SCALAR_UINT) {
    if (left.uint > INT64_MAX) return JINJA_CMETA_OK;
    number = (int64_t)left.uint;
  } else if (left.kind == JINJA_CMETA_SCALAR_FLOAT) {
    if (!isfinite(left.floating) || left.floating < (double)INT64_MIN ||
        left.floating >= -(double)INT64_MIN || trunc(left.floating) != left.floating)
      return JINJA_CMETA_OK;
    number = (int64_t)left.floating;
  } else return JINJA_CMETA_OK;
  if (range->step > 0) {
    if (number < range->start || number >= range->stop) return JINJA_CMETA_OK;
    distance = (uint64_t)number - (uint64_t)range->start;
    stride = (uint64_t)range->step;
  } else {
    if (number > range->start || number <= range->stop) return JINJA_CMETA_OK;
    distance = (uint64_t)range->start - (uint64_t)number;
    stride = UINT64_C(0) - (uint64_t)range->step;
  }
  *found = distance % stride == 0u;
  if (*found) *position = distance / stride;
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_value_divisibleby(size_t max_string_bytes,
    const JINJA_CMETA_VALUE *value, const JINJA_CMETA_VALUE *divisor, int *result) {
  enum { DIVISIBILITY_OPERANDS = 2 };
  const JINJA_CMETA_VALUE *operands[DIVISIBILITY_OPERANDS] = {value, divisor};
  uint64_t magnitudes[DIVISIBILITY_OPERANDS] = {0};
  double numbers[DIVISIBILITY_OPERANDS] = {0};
  int floating = 0;
  for (size_t i = 0u; i < DIVISIBILITY_OPERANDS; ++i) {
    JINJA_CMETA_SCALAR scalar;
    JINJA_CMETA_STATUS status = jinja_scalar_from_value(max_string_bytes, operands[i], &scalar);
    if (status != JINJA_CMETA_OK) return status;
    switch (scalar.kind) {
    case JINJA_CMETA_SCALAR_BOOL:
      magnitudes[i] = scalar.boolean != 0;
      numbers[i] = (double)magnitudes[i];
      break;
    case JINJA_CMETA_SCALAR_SINT:
      magnitudes[i] = jinja_integer_magnitude(scalar.sint);
      numbers[i] = (double)scalar.sint;
      break;
    case JINJA_CMETA_SCALAR_UINT:
      magnitudes[i] = scalar.uint;
      numbers[i] = (double)scalar.uint;
      break;
    case JINJA_CMETA_SCALAR_FLOAT:
      floating = 1;
      numbers[i] = scalar.floating;
      break;
    default: return JINJA_CMETA_ERR_RENDER;
    }
  }
  if (floating) {
    if (numbers[1] == 0.0) return JINJA_CMETA_ERR_RENDER;
    *result = fmod(numbers[0], numbers[1]) == 0.0;
  } else {
    if (magnitudes[1] == 0u) return JINJA_CMETA_ERR_RENDER;
    /* Divisibility ignores signs; unsigned magnitudes avoid INT64_MIN / -1 overflow. */
    *result = magnitudes[0] % magnitudes[1] == 0u;
  }
  return JINJA_CMETA_OK;
}

/* A direct loop already owns its cursor. This temporary view never owns
 * consumption state or escapes the synchronous operation. */
JINJA_CMETA_ITERATOR_STATE *jinja_iterator_for_value(
    const JINJA_CMETA_VALUE *value, JINJA_CMETA_ITERATOR_STATE *loop_view) {
  if (value->kind != JINJA_CMETA_VALUE_LOOP) return value->iterator;
  *loop_view = (JINJA_CMETA_ITERATOR_STATE){
      .kind = JINJA_CMETA_ITERATOR_LOOP, .loop = value->loop};
  return loop_view;
}
