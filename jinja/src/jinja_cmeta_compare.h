#ifndef JINJA_CMETA_COMPARE_H
#define JINJA_CMETA_COMPARE_H

#include "jinja_cmeta_value.h"

struct JINJA_CMETA_PROVIDER;

/* Single authoritative value policy and traversal budget for the whole render.
 * Node and string limits also govern the executor's allocations. The active
 * template changes strict_undefined in place; recursive comparison and JSON
 * share the same visit/depth counters. Only consuming iterator membership
 * enters the executor, via its existing canonical iterator operation. */
typedef struct JINJA_CMETA_VALUE_SEMANTICS {
  struct JINJA_CMETA_PROVIDER *iterator_owner;
  size_t node_capacity;
  size_t max_string_bytes;
  size_t max_value_visits;
  size_t value_visits;
  unsigned max_value_depth;
  unsigned value_depth;
  const char *value_limit_error;
  int strict_undefined;
} JINJA_CMETA_VALUE_SEMANTICS;

JINJA_CMETA_STATUS jinja_iterator_next(struct JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_ITERATOR_STATE *source, JINJA_CMETA_VALUE *result, int *found);

JINJA_CMETA_STATUS jinja_value_traversal_enter(JINJA_CMETA_VALUE_SEMANTICS *semantics);

JINJA_CMETA_STATUS jinja_compare_values(JINJA_CMETA_VALUE_SEMANTICS *semantics,
    const JINJA_CMETA_VALUE *left_value, const JINJA_CMETA_VALUE *right_value,
    JINJA_CMETA_COMPARISON_KIND comparison, size_t depth, int *result);

JINJA_CMETA_STATUS jinja_same_value(JINJA_CMETA_VALUE_SEMANTICS *semantics,
    const JINJA_CMETA_VALUE *left, const JINJA_CMETA_VALUE *right, int *result);

JINJA_CMETA_STATUS jinja_container_equal(JINJA_CMETA_VALUE_SEMANTICS *semantics,
    const JINJA_CMETA_VALUE *left, const JINJA_CMETA_VALUE *right, size_t depth, int *result);

JINJA_CMETA_STATUS jinja_dict_key_equal(JINJA_CMETA_VALUE_SEMANTICS *semantics,
                                               const JINJA_CMETA_VALUE *left,
                                               const JINJA_CMETA_VALUE *right, size_t depth,
                                               int *equal);

JINJA_CMETA_STATUS jinja_map_unique_count(
    JINJA_CMETA_VALUE_SEMANTICS *semantics, JINJA_CMETA_BORROWED_VIEW node,
    size_t depth, size_t *count);

JINJA_CMETA_STATUS jinja_map_key_by_unique_index(
    JINJA_CMETA_VALUE_SEMANTICS *semantics, JINJA_CMETA_BORROWED_VIEW node,
    size_t unique_index, size_t depth, JINJA_CMETA_VALUE *key);

JINJA_CMETA_STATUS jinja_map_lookup(
    JINJA_CMETA_VALUE_SEMANTICS *semantics, JINJA_CMETA_BORROWED_VIEW node,
    const JINJA_CMETA_VALUE *key, size_t depth,
    JINJA_CMETA_VALUE *value);

JINJA_CMETA_STATUS jinja_collection_item_value(JINJA_CMETA_VALUE_SEMANTICS *semantics,
                                                      const JINJA_CMETA_VALUE *collection,
                                                      size_t position, size_t depth,
                                                      JINJA_CMETA_VALUE *value);

JINJA_CMETA_STATUS jinja_dict_entry_value(JINJA_CMETA_VALUE_SEMANTICS *semantics,
                                                 const JINJA_CMETA_VALUE *dict, size_t position,
                                                 size_t depth, JINJA_CMETA_VALUE *key,
                                                 JINJA_CMETA_VALUE *value);

JINJA_CMETA_STATUS jinja_dict_key_hashable(JINJA_CMETA_VALUE_SEMANTICS *semantics,
    const JINJA_CMETA_VALUE *key, int *hashable);

JINJA_CMETA_STATUS jinja_dict_entry_is_first(JINJA_CMETA_VALUE_SEMANTICS *semantics,
                                                    const JINJA_CMETA_VALUE *dict, size_t position,
                                                    size_t depth, int *first);

JINJA_CMETA_STATUS jinja_dict_lookup(JINJA_CMETA_VALUE_SEMANTICS *semantics,
                                            const JINJA_CMETA_VALUE *dict,
                                            const JINJA_CMETA_VALUE *key, size_t depth,
                                            JINJA_CMETA_VALUE *value, int *found);

JINJA_CMETA_STATUS jinja_dict_unique_count(JINJA_CMETA_VALUE_SEMANTICS *semantics,
                                                  const JINJA_CMETA_VALUE *dict, size_t depth,
                                                  size_t *count);

JINJA_CMETA_STATUS jinja_dict_key_by_unique_index(JINJA_CMETA_VALUE_SEMANTICS *semantics,
                                                         const JINJA_CMETA_VALUE *dict,
                                                         size_t unique_index, size_t depth,
                                                         JINJA_CMETA_VALUE *key);

#endif
