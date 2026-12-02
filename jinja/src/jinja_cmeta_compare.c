#include "jinja_cmeta_compare.h"
#include "jinja_cmeta_value_ops.h"
#include "jinja_cmeta_borrow.h"

#include <stdint.h>

/* One render owns the cumulative work budget; expression/call boundaries must
 * not reset it. Successful entries are paired with an exit even on failure. */
JINJA_CMETA_STATUS jinja_value_traversal_enter(JINJA_CMETA_VALUE_SEMANTICS *semantics) {
  if (semantics == NULL) return JINJA_CMETA_ERR_RENDER;
  if (semantics->value_depth >= semantics->max_value_depth) {
    semantics->value_limit_error = "value traversal depth limit exceeded";
    return JINJA_CMETA_ERR_CAPACITY;
  }
  if (semantics->value_visits >= semantics->max_value_visits) {
    semantics->value_limit_error = "value comparison/key visit budget exceeded";
    return JINJA_CMETA_ERR_CAPACITY;
  }
  ++semantics->value_depth;
  ++semantics->value_visits;
  return JINJA_CMETA_OK;
}


/* Container probes use identity-or-equality; standalone NaN == NaN remains false. */
JINJA_CMETA_STATUS jinja_container_equal(JINJA_CMETA_VALUE_SEMANTICS *semantics,
    const JINJA_CMETA_VALUE *left, const JINJA_CMETA_VALUE *right, size_t depth, int *result) {
  /* Native containers may retain unread borrowed fields. Traverse even aliases
   * so identity cannot suppress the existing metadata and byte-limit checks. */
  if (jinja_value_is_container(left->kind) || jinja_value_is_container(right->kind))
    return jinja_compare_values(semantics, left, right, JINJA_CMETA_COMPARISON_EQUAL, depth, result);
  int same = 0;
  JINJA_CMETA_STATUS status = jinja_same_value(semantics, left, right, &same);
  if (status != JINJA_CMETA_OK) return status;
  if (!same)
    return jinja_compare_values(semantics, left, right, JINJA_CMETA_COMPARISON_EQUAL, depth, result);

  status = jinja_value_traversal_enter(semantics);
  if (status != JINJA_CMETA_OK) return status;
  /* A borrowed scalar's address is not proof that its metadata or byte view is valid. */
  JINJA_CMETA_SCALAR ignored;
  if (left->kind == JINJA_CMETA_VALUE_BORROWED)
    status = jinja_scalar_from_value(semantics->max_string_bytes, left, &ignored);
  if (status == JINJA_CMETA_OK && right->kind == JINJA_CMETA_VALUE_BORROWED)
    status = jinja_scalar_from_value(semantics->max_string_bytes, right, &ignored);
  if (status == JINJA_CMETA_OK) *result = 1;
  --semantics->value_depth;
  return status;
}


static JINJA_CMETA_STATUS jinja_map_entry_value(
    JINJA_CMETA_BORROWED_VIEW node, size_t position,
    JINJA_CMETA_VALUE *key, JINJA_CMETA_VALUE *value, size_t *raw_count) {
  const void *key_object = NULL;
  const void *value_object = NULL;
  const cmeta_data_desc *key_data = NULL;
  const cmeta_data_desc *value_data = NULL;
  JINJA_CMETA_STATUS status;

  if (key == NULL || value == NULL)
    return JINJA_CMETA_ERR_RENDER;
  status = jinja_map_entry_at(
      node, position, &key_object, &key_data, &value_object, &value_data,
      raw_count);
  if (status != JINJA_CMETA_OK) return status;
  if (key_object == NULL || value_object == NULL ||
      key_data == NULL || value_data == NULL)
    return JINJA_CMETA_ERR_METADATA;
  *key = (JINJA_CMETA_VALUE){
      .kind = JINJA_CMETA_VALUE_BORROWED,
      .borrowed = {.object = key_object, .desc = key_data}};
  *value = (JINJA_CMETA_VALUE){
      .kind = JINJA_CMETA_VALUE_BORROWED,
      .borrowed = {.object = value_object, .desc = value_data}};
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_map_entry_is_first(
    JINJA_CMETA_VALUE_SEMANTICS *semantics, JINJA_CMETA_BORROWED_VIEW node,
    size_t position, size_t depth, int *first) {
  JINJA_CMETA_VALUE key;
  JINJA_CMETA_VALUE ignored;
  size_t i;
  JINJA_CMETA_STATUS status;

  if (semantics == NULL || first == NULL)
    return JINJA_CMETA_ERR_RENDER;
  status = jinja_map_entry_value(node, position, &key, &ignored, NULL);
  if (status != JINJA_CMETA_OK) return status;
  for (i = 0u; i < position; ++i) {
    JINJA_CMETA_VALUE candidate;
    int equal = 0;
    status = jinja_map_entry_value(node, i, &candidate, &ignored, NULL);
    if (status == JINJA_CMETA_OK)
      status = jinja_dict_key_equal(
          semantics, &key, &candidate, depth + 1u, &equal);
    if (status != JINJA_CMETA_OK) return status;
    if (equal) {
      *first = 0;
      return JINJA_CMETA_OK;
    }
  }
  *first = 1;
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_map_unique_count(
    JINJA_CMETA_VALUE_SEMANTICS *semantics, JINJA_CMETA_BORROWED_VIEW node,
    size_t depth, size_t *count) {
  const cmeta_data_map_ops *ops;
  size_t raw_count = 0u;
  size_t result = 0u;
  size_t position;
  JINJA_CMETA_STATUS status;

  if (semantics == NULL || count == NULL ||
      !jinja_is_map_desc(node.desc))
    return JINJA_CMETA_ERR_RENDER;
  status = jinja_map_raw_length(node, &raw_count);
  if (status != JINJA_CMETA_OK) return status;
  if (raw_count > semantics->node_capacity)
    return JINJA_CMETA_ERR_CAPACITY;
  ops = cmeta_data_map_ops_of(node.desc);
  if (ops == NULL) return JINJA_CMETA_ERR_METADATA;
  if ((ops->flags & CMETA_DATA_MAP_UNIQUE_KEYS) != 0u) {
    *count = raw_count;
    return JINJA_CMETA_OK;
  }
  for (position = 0u; position < raw_count; ++position) {
    int first = 0;
    status = jinja_map_entry_is_first(
        semantics, node, position, depth, &first);
    if (status != JINJA_CMETA_OK) return status;
    if (first) ++result;
  }
  *count = result;
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_map_key_by_unique_index(
    JINJA_CMETA_VALUE_SEMANTICS *semantics, JINJA_CMETA_BORROWED_VIEW node,
    size_t unique_index, size_t depth, JINJA_CMETA_VALUE *key) {
  const cmeta_data_map_ops *ops;
  size_t raw_count = 0u;
  size_t current = 0u;
  size_t position;
  JINJA_CMETA_STATUS status;

  if (semantics == NULL || key == NULL ||
      !jinja_is_map_desc(node.desc))
    return JINJA_CMETA_ERR_RENDER;
  status = jinja_map_raw_length(node, &raw_count);
  if (status != JINJA_CMETA_OK) return status;
  if (raw_count > semantics->node_capacity)
    return JINJA_CMETA_ERR_CAPACITY;
  ops = cmeta_data_map_ops_of(node.desc);
  if (ops == NULL) return JINJA_CMETA_ERR_METADATA;
  for (position = 0u; position < raw_count; ++position) {
    JINJA_CMETA_VALUE candidate;
    JINJA_CMETA_VALUE ignored;
    int first = 1;
    if ((ops->flags & CMETA_DATA_MAP_UNIQUE_KEYS) == 0u) {
      status = jinja_map_entry_is_first(
          semantics, node, position, depth, &first);
      if (status != JINJA_CMETA_OK) return status;
      if (!first) continue;
    }
    if (current++ != unique_index) continue;
    status = jinja_map_entry_value(
        node, position, &candidate, &ignored, NULL);
    if (status != JINJA_CMETA_OK) return status;
    *key = candidate;
    return JINJA_CMETA_OK;
  }
  return JINJA_CMETA_ERR_RENDER;
}

JINJA_CMETA_STATUS jinja_map_lookup(
    JINJA_CMETA_VALUE_SEMANTICS *semantics, JINJA_CMETA_BORROWED_VIEW node,
    const JINJA_CMETA_VALUE *key, size_t depth,
    JINJA_CMETA_VALUE *value) {
  size_t raw_count = 0u;
  size_t position;
  JINJA_CMETA_STATUS status;

  if (semantics == NULL || key == NULL || value == NULL ||
      !jinja_is_map_desc(node.desc))
    return JINJA_CMETA_ERR_RENDER;
  *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
  status = jinja_map_raw_length(node, &raw_count);
  if (status != JINJA_CMETA_OK) return status;
  if (raw_count > semantics->node_capacity)
    return JINJA_CMETA_ERR_CAPACITY;
  for (position = 0u; position < raw_count; ++position) {
    JINJA_CMETA_VALUE candidate;
    JINJA_CMETA_VALUE candidate_value;
    int equal = 0;
    status = jinja_map_entry_value(
        node, position, &candidate, &candidate_value, NULL);
    if (status == JINJA_CMETA_OK)
      status = jinja_dict_key_equal(
          semantics, key, &candidate, depth + 1u, &equal);
    if (status != JINJA_CMETA_OK) return status;
    if (equal) *value = candidate_value; /* repeated keys: last value wins */
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_map_contains_key(
    JINJA_CMETA_VALUE_SEMANTICS *semantics, JINJA_CMETA_BORROWED_VIEW node,
    const JINJA_CMETA_VALUE *key, size_t depth, int *found) {
  size_t raw_count = 0u;
  size_t position;
  JINJA_CMETA_STATUS status;

  if (semantics == NULL || key == NULL || found == NULL ||
      !jinja_is_map_desc(node.desc))
    return JINJA_CMETA_ERR_RENDER;
  *found = 0;
  status = jinja_map_raw_length(node, &raw_count);
  if (status != JINJA_CMETA_OK) return status;
  if (raw_count > semantics->node_capacity)
    return JINJA_CMETA_ERR_CAPACITY;
  for (position = 0u; position < raw_count; ++position) {
    JINJA_CMETA_VALUE candidate;
    JINJA_CMETA_VALUE ignored;
    int equal = 0;
    status = jinja_map_entry_value(
        node, position, &candidate, &ignored, NULL);
    if (status == JINJA_CMETA_OK)
      status = jinja_dict_key_equal(
          semantics, key, &candidate, depth + 1u, &equal);
    if (status != JINJA_CMETA_OK) return status;
    if (equal) {
      *found = 1;
      return JINJA_CMETA_OK;
    }
  }
  return JINJA_CMETA_OK;
}


JINJA_CMETA_STATUS jinja_dict_entry_value(JINJA_CMETA_VALUE_SEMANTICS *semantics,
                                                 const JINJA_CMETA_VALUE *dict, size_t position,
                                                 size_t depth, JINJA_CMETA_VALUE *key,
                                                 JINJA_CMETA_VALUE *value) {
  (void)depth;
  if (semantics == NULL || dict == NULL || key == NULL || value == NULL ||
      dict->kind != JINJA_CMETA_VALUE_DICT || position >= dict->collection_item_count ||
      dict->collection_values == NULL || position > SIZE_MAX / 2u)
    return JINJA_CMETA_ERR_RENDER;
  *key = dict->collection_values[position * 2u];
  *value = dict->collection_values[position * 2u + 1u];
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_dict_key_hashable_impl(JINJA_CMETA_VALUE_SEMANTICS *semantics,
    const JINJA_CMETA_VALUE *key, int *hashable);

JINJA_CMETA_STATUS jinja_dict_key_hashable(JINJA_CMETA_VALUE_SEMANTICS *semantics,
    const JINJA_CMETA_VALUE *key, int *hashable) {
  if (key == NULL || hashable == NULL) return JINJA_CMETA_ERR_RENDER;
  JINJA_CMETA_STATUS status = jinja_value_traversal_enter(semantics);
  if (status != JINJA_CMETA_OK) return status;
  status = jinja_dict_key_hashable_impl(semantics, key, hashable);
  --semantics->value_depth;
  return status;
}

static JINJA_CMETA_STATUS jinja_dict_key_hashable_impl(JINJA_CMETA_VALUE_SEMANTICS *semantics,
    const JINJA_CMETA_VALUE *key, int *hashable) {
  size_t i;

  if (key->kind == JINJA_CMETA_VALUE_CALLABLE || key->kind == JINJA_CMETA_VALUE_TEMPLATE ||
      key->kind == JINJA_CMETA_VALUE_MODULE ||
      key->kind == JINJA_CMETA_VALUE_CYCLER || key->kind == JINJA_CMETA_VALUE_JOINER) {
    *hashable = 1;
    return JINJA_CMETA_OK;
  }
  if (key->kind == JINJA_CMETA_VALUE_ITERATOR) {
    if (key->iterator == NULL) return JINJA_CMETA_ERR_RENDER;
    *hashable = 1;
    return JINJA_CMETA_OK;
  }
  if (key->kind == JINJA_CMETA_VALUE_NAMESPACE) {
    *hashable = key->namespace_dict != NULL;
    return JINJA_CMETA_OK;
  }
  if (key->kind == JINJA_CMETA_VALUE_LIST || key->kind == JINJA_CMETA_VALUE_DICT) {
    *hashable = 0;
    return JINJA_CMETA_OK;
  }
  if (key->kind == JINJA_CMETA_VALUE_TUPLE) {
    for (i = 0u; i < key->collection_item_count; ++i) {
      JINJA_CMETA_VALUE item;
      JINJA_CMETA_STATUS status = jinja_collection_item_value(semantics, key, i, 0u, &item);
      if (status != JINJA_CMETA_OK) return status;
      status = jinja_dict_key_hashable(semantics, &item, hashable);
      if (status != JINJA_CMETA_OK || !*hashable) return status;
    }
    *hashable = 1;
    return JINJA_CMETA_OK;
  }
  if (key->kind == JINJA_CMETA_VALUE_BORROWED) {
    const cmeta_data_desc *desc = key->borrowed.desc;
    if (key->borrowed.object == NULL || !cmeta_data_desc_valid(desc)) return JINJA_CMETA_ERR_METADATA;
    *hashable = desc->kind == CMETA_DATA_BOOL || desc->kind == CMETA_DATA_SINT ||
                desc->kind == CMETA_DATA_UINT || desc->kind == CMETA_DATA_FLOAT ||
                desc->kind == CMETA_DATA_STRING || desc->kind == CMETA_DATA_BYTES;
    return JINJA_CMETA_OK;
  }
  *hashable = 1;
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_dict_key_equal(JINJA_CMETA_VALUE_SEMANTICS *semantics,
                                               const JINJA_CMETA_VALUE *left,
                                               const JINJA_CMETA_VALUE *right, size_t depth,
                                               int *equal) {
  int hashable;
  JINJA_CMETA_STATUS status = jinja_dict_key_hashable(semantics, left, &hashable);
  if (status != JINJA_CMETA_OK) return status;
  if (!hashable) return JINJA_CMETA_ERR_RENDER;
  status = jinja_dict_key_hashable(semantics, right, &hashable);
  if (status != JINJA_CMETA_OK) return status;
  if (!hashable) return JINJA_CMETA_ERR_RENDER;
  return jinja_container_equal(semantics, left, right, depth + 1u, equal);
}

JINJA_CMETA_STATUS jinja_dict_entry_is_first(JINJA_CMETA_VALUE_SEMANTICS *semantics,
                                                    const JINJA_CMETA_VALUE *dict, size_t position,
                                                    size_t depth, int *first) {
  JINJA_CMETA_VALUE key;
  JINJA_CMETA_VALUE ignored;
  size_t i;
  JINJA_CMETA_STATUS status =
      jinja_dict_entry_value(semantics, dict, position, depth, &key, &ignored);
  if (status != JINJA_CMETA_OK) return status;
  for (i = 0u; i < position; ++i) {
    JINJA_CMETA_VALUE candidate;
    int equal = 0;
    status = jinja_dict_entry_value(semantics, dict, i, depth, &candidate, &ignored);
    if (status == JINJA_CMETA_OK)
      status = jinja_dict_key_equal(semantics, &key, &candidate, depth + 1u, &equal);
    if (status != JINJA_CMETA_OK) return status;
    if (equal) {
      *first = 0;
      return JINJA_CMETA_OK;
    }
  }
  {
    int hashable;
    status = jinja_dict_key_hashable(semantics, &key, &hashable);
    if (status != JINJA_CMETA_OK) return status;
    if (!hashable) return JINJA_CMETA_ERR_RENDER;
  }
  *first = 1;
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_dict_lookup(JINJA_CMETA_VALUE_SEMANTICS *semantics,
                                            const JINJA_CMETA_VALUE *dict,
                                            const JINJA_CMETA_VALUE *key, size_t depth,
                                            JINJA_CMETA_VALUE *value, int *found) {
  size_t position;
  int hashable;
  JINJA_CMETA_STATUS status;

  if (semantics == NULL || dict == NULL || key == NULL || value == NULL || found == NULL ||
      dict->kind != JINJA_CMETA_VALUE_DICT)
    return JINJA_CMETA_ERR_RENDER;
  status = jinja_dict_key_hashable(semantics, key, &hashable);
  if (status != JINJA_CMETA_OK) return status;
  if (!hashable) return JINJA_CMETA_ERR_RENDER;
  *found = 0;
  *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
  for (position = dict->collection_item_count; position != 0u; --position) {
    JINJA_CMETA_VALUE candidate;
    JINJA_CMETA_VALUE candidate_value;
    int equal = 0;
    status =
        jinja_dict_entry_value(semantics, dict, position - 1u, depth, &candidate, &candidate_value);
    if (status == JINJA_CMETA_OK)
      status = jinja_dict_key_equal(semantics, key, &candidate, depth + 1u, &equal);
    if (status != JINJA_CMETA_OK) return status;
    if (equal) {
      *value = candidate_value;
      *found = 1;
      return JINJA_CMETA_OK;
    }
  }
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_dict_unique_count(JINJA_CMETA_VALUE_SEMANTICS *semantics,
                                                  const JINJA_CMETA_VALUE *dict, size_t depth,
                                                  size_t *count) {
  size_t position;
  size_t result = 0u;

  if (semantics == NULL || dict == NULL || count == NULL || dict->kind != JINJA_CMETA_VALUE_DICT)
    return JINJA_CMETA_ERR_RENDER;
  for (position = 0u; position < dict->collection_item_count; ++position) {
    int first;
    JINJA_CMETA_STATUS status = jinja_dict_entry_is_first(semantics, dict, position, depth, &first);
    if (status != JINJA_CMETA_OK) return status;
    if (first) ++result;
  }
  *count = result;
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_dict_key_by_unique_index(JINJA_CMETA_VALUE_SEMANTICS *semantics,
                                                         const JINJA_CMETA_VALUE *dict,
                                                         size_t unique_index, size_t depth,
                                                         JINJA_CMETA_VALUE *key) {
  size_t position;
  size_t current = 0u;

  if (semantics == NULL || dict == NULL || key == NULL || dict->kind != JINJA_CMETA_VALUE_DICT)
    return JINJA_CMETA_ERR_RENDER;
  for (position = 0u; position < dict->collection_item_count; ++position) {
    JINJA_CMETA_VALUE ignored;
    int first;
    JINJA_CMETA_STATUS status = jinja_dict_entry_is_first(semantics, dict, position, depth, &first);
    if (status != JINJA_CMETA_OK) return status;
    if (!first) continue;
    if (current == unique_index)
      return jinja_dict_entry_value(semantics, dict, position, depth, key, &ignored);
    ++current;
  }
  return JINJA_CMETA_ERR_RENDER;
}

JINJA_CMETA_STATUS jinja_collection_item_value(JINJA_CMETA_VALUE_SEMANTICS *semantics,
                                                      const JINJA_CMETA_VALUE *collection,
                                                      size_t position, size_t depth,
                                                      JINJA_CMETA_VALUE *value) {
  (void)depth;
  if (semantics == NULL || collection == NULL || value == NULL ||
      !jinja_value_is_collection(collection->kind) ||
      position >= collection->collection_item_count || collection->collection_values == NULL)
    return JINJA_CMETA_ERR_RENDER;
  *value = collection->collection_values[position];
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_collection_compare(JINJA_CMETA_VALUE_SEMANTICS *semantics,
                                                   const JINJA_CMETA_VALUE *left,
                                                   const JINJA_CMETA_VALUE *right,
                                                   JINJA_CMETA_COMPARISON_KIND comparison,
                                                   size_t depth, int *result) {
  size_t common;
  size_t i;

  if (semantics == NULL || left == NULL || right == NULL || result == NULL ||
      !jinja_value_is_collection(left->kind) || !jinja_value_is_collection(right->kind))
    return JINJA_CMETA_ERR_RENDER;
  if ((comparison == JINJA_CMETA_COMPARISON_EQUAL ||
       comparison == JINJA_CMETA_COMPARISON_NOT_EQUAL) &&
      left->kind != right->kind) {
    *result = comparison == JINJA_CMETA_COMPARISON_NOT_EQUAL;
    return JINJA_CMETA_OK;
  }
  if (left->kind != right->kind) return JINJA_CMETA_ERR_RENDER;
  if ((comparison == JINJA_CMETA_COMPARISON_EQUAL ||
       comparison == JINJA_CMETA_COMPARISON_NOT_EQUAL) &&
      left->collection_item_count != right->collection_item_count) {
    *result = comparison == JINJA_CMETA_COMPARISON_NOT_EQUAL;
    return JINJA_CMETA_OK;
  }

  common = left->collection_item_count < right->collection_item_count
               ? left->collection_item_count
               : right->collection_item_count;
  for (i = 0u; i < common; ++i) {
    JINJA_CMETA_VALUE left_item;
    JINJA_CMETA_VALUE right_item;
    JINJA_CMETA_STATUS status;
    int equal = 0;

    status = jinja_collection_item_value(semantics, left, i, depth, &left_item);
    if (status == JINJA_CMETA_OK)
      status = jinja_collection_item_value(semantics, right, i, depth, &right_item);
    if (status == JINJA_CMETA_OK)
      status = jinja_container_equal(semantics, &left_item, &right_item, depth + 1u, &equal);
    if (status != JINJA_CMETA_OK) return status;
    if (!equal) {
      if (comparison == JINJA_CMETA_COMPARISON_EQUAL ||
          comparison == JINJA_CMETA_COMPARISON_NOT_EQUAL) {
        *result = comparison == JINJA_CMETA_COMPARISON_NOT_EQUAL;
        return JINJA_CMETA_OK;
      }
      return jinja_compare_values(
          semantics, &left_item, &right_item,
          comparison == JINJA_CMETA_COMPARISON_LESS_EQUAL      ? JINJA_CMETA_COMPARISON_LESS
          : comparison == JINJA_CMETA_COMPARISON_GREATER_EQUAL ? JINJA_CMETA_COMPARISON_GREATER
                                                               : comparison,
          depth + 1u, result);
    }
  }

  switch (comparison) {
  case JINJA_CMETA_COMPARISON_EQUAL:
  case JINJA_CMETA_COMPARISON_LESS_EQUAL:
  case JINJA_CMETA_COMPARISON_GREATER_EQUAL:
    *result = left->collection_item_count == right->collection_item_count;
    if (comparison == JINJA_CMETA_COMPARISON_LESS_EQUAL)
      *result = left->collection_item_count <= right->collection_item_count;
    else if (comparison == JINJA_CMETA_COMPARISON_GREATER_EQUAL)
      *result = left->collection_item_count >= right->collection_item_count;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_COMPARISON_NOT_EQUAL:
    *result = left->collection_item_count != right->collection_item_count;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_COMPARISON_LESS:
    *result = left->collection_item_count < right->collection_item_count;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_COMPARISON_GREATER:
    *result = left->collection_item_count > right->collection_item_count;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_COMPARISON_IN:
  case JINJA_CMETA_COMPARISON_NOT_IN:
    return JINJA_CMETA_ERR_RENDER;
  }
  return JINJA_CMETA_ERR_RENDER;
}

static JINJA_CMETA_STATUS jinja_dict_compare(JINJA_CMETA_VALUE_SEMANTICS *semantics,
                                             const JINJA_CMETA_VALUE *left,
                                             const JINJA_CMETA_VALUE *right,
                                             JINJA_CMETA_COMPARISON_KIND comparison, size_t depth,
                                             int *result) {
  size_t left_count = 0u;
  size_t right_count = 0u;
  size_t position;
  JINJA_CMETA_STATUS status;

  if (semantics == NULL || left == NULL || right == NULL || result == NULL ||
      left->kind != JINJA_CMETA_VALUE_DICT || right->kind != JINJA_CMETA_VALUE_DICT)
    return JINJA_CMETA_ERR_RENDER;
  if (comparison != JINJA_CMETA_COMPARISON_EQUAL && comparison != JINJA_CMETA_COMPARISON_NOT_EQUAL)
    return JINJA_CMETA_ERR_RENDER;
  status = jinja_dict_unique_count(semantics, left, depth, &left_count);
  if (status == JINJA_CMETA_OK)
    status = jinja_dict_unique_count(semantics, right, depth, &right_count);
  if (status != JINJA_CMETA_OK) return status;
  if (left_count != right_count) {
    *result = comparison == JINJA_CMETA_COMPARISON_NOT_EQUAL;
    return JINJA_CMETA_OK;
  }
  for (position = 0u; position < left->collection_item_count; ++position) {
    JINJA_CMETA_VALUE key;
    JINJA_CMETA_VALUE left_value;
    JINJA_CMETA_VALUE right_value;
    int first;
    int found = 0;
    int equal = 0;

    status = jinja_dict_entry_is_first(semantics, left, position, depth, &first);
    if (status != JINJA_CMETA_OK) return status;
    if (!first) continue;
    status = jinja_dict_entry_value(semantics, left, position, depth, &key, &left_value);
    if (status == JINJA_CMETA_OK)
      status = jinja_dict_lookup(semantics, left, &key, depth + 1u, &left_value, &found);
    if (status == JINJA_CMETA_OK && !found) status = JINJA_CMETA_ERR_RENDER;
    if (status == JINJA_CMETA_OK)
      status = jinja_dict_lookup(semantics, right, &key, depth + 1u, &right_value, &found);
    if (status != JINJA_CMETA_OK) return status;
    if (!found) {
      *result = comparison == JINJA_CMETA_COMPARISON_NOT_EQUAL;
      return JINJA_CMETA_OK;
    }
    status = jinja_container_equal(semantics, &left_value, &right_value, depth + 1u, &equal);
    if (status != JINJA_CMETA_OK) return status;
    if (!equal) {
      *result = comparison == JINJA_CMETA_COMPARISON_NOT_EQUAL;
      return JINJA_CMETA_OK;
    }
  }
  *result = comparison == JINJA_CMETA_COMPARISON_EQUAL;
  return JINJA_CMETA_OK;
}


static JINJA_CMETA_STATUS jinja_membership_result(JINJA_CMETA_VALUE_SEMANTICS *semantics,
                                                  const JINJA_CMETA_VALUE *left_value,
                                                  const JINJA_CMETA_VALUE *right_value,
                                                  size_t depth, int *result) {
  JINJA_CMETA_SCALAR left;
  JINJA_CMETA_SCALAR right;
  JINJA_CMETA_STATUS status;

  if (semantics == NULL || left_value == NULL || right_value == NULL || result == NULL)
    return JINJA_CMETA_ERR_RENDER;
  if (right_value->kind == JINJA_CMETA_VALUE_UNDEFINED) {
    *result = 0;
    return JINJA_CMETA_OK;
  }
  if (right_value->kind == JINJA_CMETA_VALUE_ITERATOR ||
      right_value->kind == JINJA_CMETA_VALUE_LOOP) {
    JINJA_CMETA_VALUE receiver = *right_value;
    /* Search consumes through the first match, or through exhaustion. Tuple
       creation uses the same bounded workspace and cursor commit as first. */
    for (;;) {
      JINJA_CMETA_VALUE candidate;
      int found;
      status = jinja_iterator_next(semantics->iterator_owner,
          jinja_iterator_for_value(&receiver, &(JINJA_CMETA_ITERATOR_STATE){0}),
          &candidate, &found);
      if (status != JINJA_CMETA_OK) return status;
      if (!found) {
        *result = 0;
        return JINJA_CMETA_OK;
      }
      status = jinja_container_equal(semantics, left_value, &candidate, depth + 1u, result);
      if (status != JINJA_CMETA_OK || *result) return status;
    }
  }
  if (right_value->kind == JINJA_CMETA_VALUE_RANGE) {
    uint64_t position;
    return jinja_range_find(semantics->max_string_bytes, &right_value->range, left_value, result, &position);
  }

  if (right_value->kind == JINJA_CMETA_VALUE_DICT) {
    JINJA_CMETA_VALUE ignored;
    int found;
    status = jinja_dict_lookup(semantics, right_value, left_value, depth, &ignored, &found);
    if (status != JINJA_CMETA_OK) return status;
    *result = found;
    return JINJA_CMETA_OK;
  }
  if (jinja_value_is_collection(right_value->kind)) {
    size_t i;
    for (i = 0u; i < right_value->collection_item_count; ++i) {
      JINJA_CMETA_VALUE candidate;
      int equal = 0;
      status = jinja_collection_item_value(semantics, right_value, i, depth, &candidate);
      if (status == JINJA_CMETA_OK)
        status = jinja_container_equal(semantics, left_value, &candidate, depth + 1u, &equal);
      if (status != JINJA_CMETA_OK) return status;
      if (equal) {
        *result = 1;
        return JINJA_CMETA_OK;
      }
    }
    *result = 0;
    return JINJA_CMETA_OK;
  }

  if (right_value->kind == JINJA_CMETA_VALUE_BORROWED &&
      jinja_is_map_desc(right_value->borrowed.desc))
    return jinja_map_contains_key(
        semantics, right_value->borrowed, left_value, depth, result);

  status = jinja_scalar_from_value(semantics->max_string_bytes, right_value, &right);
  if (status == JINJA_CMETA_OK && right.kind == JINJA_CMETA_SCALAR_STRING) {
    status = jinja_scalar_from_value(semantics->max_string_bytes, left_value, &left);
    if (status != JINJA_CMETA_OK || left.kind != JINJA_CMETA_SCALAR_STRING)
      return JINJA_CMETA_ERR_RENDER;
    *result = vstr_contains(vstr_from_buf((const char *)right.data, right.size),
                            vstr_from_buf((const char *)left.data, left.size));
    return JINJA_CMETA_OK;
  }

  if (right_value->kind == JINJA_CMETA_VALUE_BORROWED &&
      jinja_is_collection_desc(right_value->borrowed.desc)) {
    cmeta_data_collection_borrow_cursor cursor = {0};
    const void *element = NULL;
    size_t count = 0u;
    size_t i;

    status = jinja_collection_borrow_begin(right_value->borrowed, &cursor);
    if (status != JINJA_CMETA_OK) return status;
    status = jinja_borrow_status(
        cmeta_data_collection_borrow_size(&cursor, &count));
    if (status != JINJA_CMETA_OK) return status;
    if (count > semantics->node_capacity) return JINJA_CMETA_ERR_CAPACITY;

    for (i = 0u; i < count; ++i) {
      cmeta_gen_status generated =
          cmeta_data_collection_borrow_next(&cursor, &element);
      JINJA_CMETA_VALUE candidate;
      int equal = 0;
      if ((generated != CMETA_GEN_VALUE &&
           generated != CMETA_GEN_VALUE_AND_DONE) ||
          element == NULL)
        return generated == CMETA_GEN_MUTATED
                   ? JINJA_CMETA_ERR_METADATA
                   : JINJA_CMETA_ERR_METADATA;
      candidate = (JINJA_CMETA_VALUE){
          .kind = JINJA_CMETA_VALUE_BORROWED,
          .borrowed = {.object = element, .desc = cursor.element}};
      status = jinja_container_equal(
          semantics, left_value, &candidate, depth + 1u, &equal);
      if (status != JINJA_CMETA_OK) return status;
      if (equal) {
        *result = 1;
        return JINJA_CMETA_OK;
      }
    }
    *result = 0;
    return JINJA_CMETA_OK;
  }
  return JINJA_CMETA_ERR_RENDER;
}

static JINJA_CMETA_STATUS jinja_compare_values_impl(JINJA_CMETA_VALUE_SEMANTICS *semantics,
                                               const JINJA_CMETA_VALUE *left_value,
                                               const JINJA_CMETA_VALUE *right_value,
                                               JINJA_CMETA_COMPARISON_KIND comparison, size_t depth,
                                               int *result) {
  JINJA_CMETA_STATUS status;

  if (comparison == JINJA_CMETA_COMPARISON_IN || comparison == JINJA_CMETA_COMPARISON_NOT_IN) {
    status = jinja_membership_result(semantics, left_value, right_value, depth, result);
    if (status == JINJA_CMETA_OK && comparison == JINJA_CMETA_COMPARISON_NOT_IN) *result = !*result;
    return status;
  }
  if (left_value->kind == JINJA_CMETA_VALUE_MISSING || right_value->kind == JINJA_CMETA_VALUE_MISSING) {
    if (comparison != JINJA_CMETA_COMPARISON_EQUAL && comparison != JINJA_CMETA_COMPARISON_NOT_EQUAL)
      return JINJA_CMETA_ERR_RENDER;
    int equal = left_value->kind == JINJA_CMETA_VALUE_MISSING && right_value->kind == JINJA_CMETA_VALUE_MISSING;
    *result = comparison == JINJA_CMETA_COMPARISON_EQUAL ? equal : !equal;
    return JINJA_CMETA_OK;
  }
  if (left_value->kind == JINJA_CMETA_VALUE_LOOP || right_value->kind == JINJA_CMETA_VALUE_LOOP) {
    if (comparison != JINJA_CMETA_COMPARISON_EQUAL && comparison != JINJA_CMETA_COMPARISON_NOT_EQUAL)
      return JINJA_CMETA_ERR_RENDER;
    int equal = left_value->kind == JINJA_CMETA_VALUE_LOOP && right_value->kind == JINJA_CMETA_VALUE_LOOP &&
        left_value->loop == right_value->loop;
    *result = comparison == JINJA_CMETA_COMPARISON_EQUAL ? equal : !equal;
    return JINJA_CMETA_OK;
  }
  if (left_value->kind == JINJA_CMETA_VALUE_CYCLER || left_value->kind == JINJA_CMETA_VALUE_JOINER ||
      right_value->kind == JINJA_CMETA_VALUE_CYCLER || right_value->kind == JINJA_CMETA_VALUE_JOINER) {
    if (comparison != JINJA_CMETA_COMPARISON_EQUAL && comparison != JINJA_CMETA_COMPARISON_NOT_EQUAL)
      return JINJA_CMETA_ERR_RENDER;
    int equal = left_value->kind == right_value->kind && left_value->helper == right_value->helper;
    *result = comparison == JINJA_CMETA_COMPARISON_EQUAL ? equal : !equal;
    return JINJA_CMETA_OK;
  }
  if (left_value->kind == JINJA_CMETA_VALUE_CALLABLE || right_value->kind == JINJA_CMETA_VALUE_CALLABLE) {
    if (comparison != JINJA_CMETA_COMPARISON_EQUAL && comparison != JINJA_CMETA_COMPARISON_NOT_EQUAL)
      return JINJA_CMETA_ERR_RENDER;
    int equal = left_value->kind == JINJA_CMETA_VALUE_CALLABLE &&
                right_value->kind == JINJA_CMETA_VALUE_CALLABLE &&
                left_value->callable.kind == right_value->callable.kind;
    if (equal) {
      const JINJA_CMETA_CALLABLE_VALUE *left = &left_value->callable;
      const JINJA_CMETA_CALLABLE_VALUE *right = &right_value->callable;
      if (left->kind == 0) equal = left->host == right->host;
      else switch (left->kind) {
      case JINJA_CMETA_EXPRESSION_RANGE_COUNT:
      case JINJA_CMETA_EXPRESSION_RANGE_INDEX:
        equal = left->range.identity == right->range.identity;
        break;
      case JINJA_CMETA_EXPRESSION_MACRO:
      case JINJA_CMETA_EXPRESSION_BLOCK:
        equal = left->closure == right->closure;
        break;
      case JINJA_CMETA_EXPRESSION_LOOP_CYCLE:
      case JINJA_CMETA_EXPRESSION_LOOP_CHANGED:
        equal = left->loop == right->loop;
        break;
      case JINJA_CMETA_EXPRESSION_CYCLER_NEXT:
      case JINJA_CMETA_EXPRESSION_CYCLER_RESET:
      case JINJA_CMETA_EXPRESSION_JOINER_CALL:
        equal = left->helper == right->helper;
        break;
      default:
        break;
      }
    }
    *result = comparison == JINJA_CMETA_COMPARISON_EQUAL ? equal : !equal;
    return JINJA_CMETA_OK;
  }
  if (left_value->kind == JINJA_CMETA_VALUE_NAMESPACE ||
      right_value->kind == JINJA_CMETA_VALUE_NAMESPACE) {
    if (comparison != JINJA_CMETA_COMPARISON_EQUAL && comparison != JINJA_CMETA_COMPARISON_NOT_EQUAL)
      return JINJA_CMETA_ERR_RENDER;
    int equal = left_value->kind == JINJA_CMETA_VALUE_NAMESPACE &&
                right_value->kind == JINJA_CMETA_VALUE_NAMESPACE &&
                left_value->namespace_dict == right_value->namespace_dict;
    *result = comparison == JINJA_CMETA_COMPARISON_EQUAL ? equal : !equal;
    return JINJA_CMETA_OK;
  }
  if (left_value->kind == JINJA_CMETA_VALUE_TEMPLATE || right_value->kind == JINJA_CMETA_VALUE_TEMPLATE ||
      left_value->kind == JINJA_CMETA_VALUE_MODULE || right_value->kind == JINJA_CMETA_VALUE_MODULE) {
    if (comparison != JINJA_CMETA_COMPARISON_EQUAL && comparison != JINJA_CMETA_COMPARISON_NOT_EQUAL)
      return JINJA_CMETA_ERR_RENDER;
    int equal = left_value->kind == right_value->kind &&
        left_value->identity.serial == right_value->identity.serial;
    *result = comparison == JINJA_CMETA_COMPARISON_EQUAL ? equal : !equal;
    return JINJA_CMETA_OK;
  }
  if (left_value->kind == JINJA_CMETA_VALUE_ITERATOR ||
      right_value->kind == JINJA_CMETA_VALUE_ITERATOR) {
    int equal;
    if (comparison != JINJA_CMETA_COMPARISON_EQUAL &&
        comparison != JINJA_CMETA_COMPARISON_NOT_EQUAL)
      return JINJA_CMETA_ERR_RENDER;
    if ((left_value->kind == JINJA_CMETA_VALUE_ITERATOR && left_value->iterator == NULL) ||
        (right_value->kind == JINJA_CMETA_VALUE_ITERATOR && right_value->iterator == NULL))
      return JINJA_CMETA_ERR_RENDER;
    equal = left_value->kind == JINJA_CMETA_VALUE_ITERATOR &&
            right_value->kind == JINJA_CMETA_VALUE_ITERATOR &&
            left_value->iterator == right_value->iterator;
    *result = comparison == JINJA_CMETA_COMPARISON_EQUAL ? equal : !equal;
    return JINJA_CMETA_OK;
  }
  if (left_value->kind == JINJA_CMETA_VALUE_RANGE || right_value->kind == JINJA_CMETA_VALUE_RANGE) {
    int equal = 0;
    if (comparison != JINJA_CMETA_COMPARISON_EQUAL &&
        comparison != JINJA_CMETA_COMPARISON_NOT_EQUAL)
      return JINJA_CMETA_ERR_RENDER;
    if (left_value->kind == JINJA_CMETA_VALUE_RANGE &&
        right_value->kind == JINJA_CMETA_VALUE_RANGE) {
      const JINJA_CMETA_RANGE *a = &left_value->range;
      const JINJA_CMETA_RANGE *b = &right_value->range;
      equal = a->count == b->count &&
              (a->count == 0u || (a->start == b->start && (a->count == 1u || a->step == b->step)));
    }
    *result = comparison == JINJA_CMETA_COMPARISON_EQUAL ? equal : !equal;
    return JINJA_CMETA_OK;
  }
  if (left_value->kind == JINJA_CMETA_VALUE_DICT || right_value->kind == JINJA_CMETA_VALUE_DICT) {
    if (left_value->kind == JINJA_CMETA_VALUE_DICT && right_value->kind == JINJA_CMETA_VALUE_DICT)
      return jinja_dict_compare(semantics, left_value, right_value, comparison, depth, result);
    if (comparison == JINJA_CMETA_COMPARISON_EQUAL ||
        comparison == JINJA_CMETA_COMPARISON_NOT_EQUAL) {
      *result = comparison == JINJA_CMETA_COMPARISON_NOT_EQUAL;
      return JINJA_CMETA_OK;
    }
    return JINJA_CMETA_ERR_RENDER;
  }
  if (jinja_value_is_collection(left_value->kind) || jinja_value_is_collection(right_value->kind)) {
    if (jinja_value_is_collection(left_value->kind) && jinja_value_is_collection(right_value->kind))
      return jinja_collection_compare(semantics, left_value, right_value, comparison, depth, result);
    if (comparison == JINJA_CMETA_COMPARISON_EQUAL ||
        comparison == JINJA_CMETA_COMPARISON_NOT_EQUAL) {
      *result = comparison == JINJA_CMETA_COMPARISON_NOT_EQUAL;
      return JINJA_CMETA_OK;
    }
    return JINJA_CMETA_ERR_RENDER;
  }
  {
    JINJA_CMETA_SCALAR left;
    JINJA_CMETA_SCALAR right;
    status = jinja_scalar_from_value(semantics->max_string_bytes, left_value, &left);
    if (status == JINJA_CMETA_OK) status = jinja_scalar_from_value(semantics->max_string_bytes, right_value, &right);
    if (status == JINJA_CMETA_OK) status = jinja_compare_scalars(&left, &right, comparison, result);
  }
  return status;
}

JINJA_CMETA_STATUS jinja_compare_values(JINJA_CMETA_VALUE_SEMANTICS *semantics,
    const JINJA_CMETA_VALUE *left_value, const JINJA_CMETA_VALUE *right_value,
    JINJA_CMETA_COMPARISON_KIND comparison, size_t depth, int *result) {
  if (left_value == NULL || right_value == NULL || result == NULL) return JINJA_CMETA_ERR_RENDER;
  if (semantics->strict_undefined &&
      (left_value->kind == JINJA_CMETA_VALUE_UNDEFINED ||
       right_value->kind == JINJA_CMETA_VALUE_UNDEFINED))
    return JINJA_CMETA_ERR_RENDER;
  JINJA_CMETA_STATUS status = jinja_value_traversal_enter(semantics);
  if (status != JINJA_CMETA_OK) return status;
  status = jinja_compare_values_impl(semantics, left_value, right_value, comparison, depth, result);
  --semantics->value_depth;
  return status;
}

/* Identity never traverses payloads or advances shared iterators. */
JINJA_CMETA_STATUS jinja_same_value(JINJA_CMETA_VALUE_SEMANTICS *semantics,
    const JINJA_CMETA_VALUE *left, const JINJA_CMETA_VALUE *right, int *result) {
  const int left_bool = left->kind == JINJA_CMETA_VALUE_BOOL ||
      (left->kind == JINJA_CMETA_VALUE_BORROWED && left->borrowed.desc != NULL && left->borrowed.desc->kind == CMETA_DATA_BOOL);
  const int right_bool = right->kind == JINJA_CMETA_VALUE_BOOL ||
      (right->kind == JINJA_CMETA_VALUE_BORROWED && right->borrowed.desc != NULL && right->borrowed.desc->kind == CMETA_DATA_BOOL);
  *result = 0;
  if (jinja_identity_equal(&left->identity, &right->identity)) {
    *result = 1;
    return JINJA_CMETA_OK;
  }
  if (left_bool || right_bool) {
    if (left_bool && right_bool) {
      JINJA_CMETA_SCALAR a = {0}, b = {0};
      JINJA_CMETA_STATUS status = jinja_scalar_from_value(semantics->max_string_bytes, left, &a);
      if (status == JINJA_CMETA_OK) status = jinja_scalar_from_value(semantics->max_string_bytes, right, &b);
      if (status != JINJA_CMETA_OK) return status;
      *result = a.boolean == b.boolean;
    }
    return JINJA_CMETA_OK;
  }
  /* The pinned CPython oracle shares these integer singleton objects. */
  enum { SMALL_INTEGER_MIN = -5, SMALL_INTEGER_MAX = 256 };
  int64_t left_integer, right_integer;
  int left_valid, right_valid;
  JINJA_CMETA_STATUS status = jinja_lookup_integer_key(semantics->max_string_bytes, left, &left_integer, &left_valid);
  if (status != JINJA_CMETA_OK) return status;
  if (left_valid && left_integer >= SMALL_INTEGER_MIN && left_integer <= SMALL_INTEGER_MAX) {
    status = jinja_lookup_integer_key(semantics->max_string_bytes, right, &right_integer, &right_valid);
    if (status != JINJA_CMETA_OK) return status;
    *result = right_valid && left_integer == right_integer;
    return JINJA_CMETA_OK;
  }
  if (left->kind != right->kind) return JINJA_CMETA_OK;
  switch (left->kind) {
  case JINJA_CMETA_VALUE_NONE:
  case JINJA_CMETA_VALUE_MISSING:
    *result = 1;
    break;
  case JINJA_CMETA_VALUE_BORROWED:
    *result = left->borrowed.object == right->borrowed.object &&
        cmeta_data_desc_equal(left->borrowed.desc, right->borrowed.desc);
    break;
  case JINJA_CMETA_VALUE_RANGE:
    *result = left->range.identity == right->range.identity;
    break;
  case JINJA_CMETA_VALUE_NAMESPACE:
    *result = left->namespace_dict == right->namespace_dict;
    break;
  case JINJA_CMETA_VALUE_CYCLER:
  case JINJA_CMETA_VALUE_JOINER:
    *result = left->helper == right->helper;
    break;
  case JINJA_CMETA_VALUE_ITERATOR:
    *result = left->iterator == right->iterator;
    break;
  case JINJA_CMETA_VALUE_LOOP:
    *result = left->loop == right->loop;
    break;
  case JINJA_CMETA_VALUE_CALLABLE:
    if (left->callable.kind != right->callable.kind) break;
    if (left->callable.kind == JINJA_CMETA_EXPRESSION_MACRO || left->callable.kind == JINJA_CMETA_EXPRESSION_BLOCK)
      *result = left->callable.closure == right->callable.closure;
    else if (left->callable.kind == JINJA_CMETA_EXPRESSION_RANGE ||
             left->callable.kind == JINJA_CMETA_EXPRESSION_DICT_CALL ||
             left->callable.kind == JINJA_CMETA_EXPRESSION_NAMESPACE ||
             left->callable.kind == JINJA_CMETA_EXPRESSION_CYCLER ||
             left->callable.kind == JINJA_CMETA_EXPRESSION_JOINER)
      *result = 1;
    break;
  case JINJA_CMETA_VALUE_TUPLE:
    if (left->collection_item_count == 0u && right->collection_item_count == 0u) {
      *result = 1;
      break;
    }
    break;
  default:
    break;
  }
  return JINJA_CMETA_OK;
}
