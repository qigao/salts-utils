#ifndef JINJA_CMETA_VALUE_OPS_H
#define JINJA_CMETA_VALUE_OPS_H

#include "jinja_cmeta_value.h"
#include "jinja_cmeta_scalar.h"

/* Representation operations only. Borrowed scalars use the caller's byte
 * limit. No evaluation, execution-frame allocation, cursor advancement or
 * identity generation belongs to this owner. */
int jinja_value_is_collection(JINJA_CMETA_VALUE_KIND kind);

int jinja_value_is_safe(const JINJA_CMETA_VALUE *value);

int jinja_expression_is_collection(JINJA_CMETA_EXPRESSION_KIND kind);

int jinja_value_is_container(JINJA_CMETA_VALUE_KIND kind);

int jinja_expression_is_container(JINJA_CMETA_EXPRESSION_KIND kind);

int jinja_value_is_string(const JINJA_CMETA_VALUE *value);

int jinja_name_equal(const char *name, size_t size, const char *expected);

JINJA_CMETA_BORROWED_VIEW jinja_node_view(const JINJA_CMETA_NODE *node);

JINJA_CMETA_VALUE jinja_value_from_node(const JINJA_CMETA_NODE *node);

int jinja_identity_equal(const JINJA_CMETA_IDENTITY *left,
    const JINJA_CMETA_IDENTITY *right);

JINJA_CMETA_STATUS jinja_scalar_from_value(size_t max_string_bytes,
                                                  const JINJA_CMETA_VALUE *value,
                                                  JINJA_CMETA_SCALAR *scalar);

JINJA_CMETA_STATUS jinja_number_from_value(size_t max_string_bytes,
                                                  const JINJA_CMETA_VALUE *value,
                                                  JINJA_CMETA_NUMBER *number);

JINJA_CMETA_STATUS jinja_lookup_integer_key(size_t max_string_bytes,
                                                   const JINJA_CMETA_VALUE *key, int64_t *index,
                                                   int *valid);

JINJA_CMETA_STATUS jinja_lookup_string_key(size_t max_string_bytes,
                                                  const JINJA_CMETA_VALUE *key, vstr *name,
                                                  int *valid);

int jinja_normalize_lookup_index(int64_t index, size_t count, size_t *normalized);

JINJA_CMETA_STATUS jinja_utf8_scalar_lookup(vstr input, int64_t index, vstr *result,
                                                   int *found);

int64_t jinja_range_item(const JINJA_CMETA_RANGE *range, uint64_t index);

const int64_t *jinja_range_property(const JINJA_CMETA_RANGE *range, const char *name,
                                           size_t size);

int jinja_range_named_value(const JINJA_CMETA_RANGE *range, vstr name, JINJA_CMETA_VALUE *value);

JINJA_CMETA_STATUS jinja_range_find(size_t max_string_bytes,
                                           const JINJA_CMETA_RANGE *range,
                                           const JINJA_CMETA_VALUE *needle, int *found,
                                           uint64_t *position);

JINJA_CMETA_STATUS jinja_value_divisibleby(size_t max_string_bytes,
    const JINJA_CMETA_VALUE *value, const JINJA_CMETA_VALUE *divisor, int *result);

/* A temporary loop view borrows, never owns or advances, the loop cursor. */
JINJA_CMETA_ITERATOR_STATE *jinja_iterator_for_value(
    const JINJA_CMETA_VALUE *value, JINJA_CMETA_ITERATOR_STATE *loop_view);

#endif
