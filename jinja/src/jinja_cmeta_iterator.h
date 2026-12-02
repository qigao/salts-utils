#ifndef JINJA_CMETA_ITERATOR_H
#define JINJA_CMETA_ITERATOR_H

#include "jinja_cmeta_executor.h"

/* Iterator execution and lazy collection processing use the existing render
 * owner. The comparison module's canonical next declaration remains in
 * jinja_cmeta_compare.h. */
JINJA_CMETA_STATUS jinja_create_iterator(JINJA_CMETA_PROVIDER *provider,
                                              JINJA_CMETA_VALUE *operand,
                                              JINJA_CMETA_ITERATOR_KIND kind,
                                              JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_iterator_remaining_bound(JINJA_CMETA_PROVIDER *provider,
                                                        const JINJA_CMETA_ITERATOR_STATE *source,
                                                        size_t *count);

JINJA_CMETA_STATUS jinja_iterator_cache_until(JINJA_CMETA_PROVIDER *provider,
                                                    JINJA_CMETA_NODE *node, size_t index);

JINJA_CMETA_STATUS jinja_sequence_edge(JINJA_CMETA_PROVIDER *provider,
                                              JINJA_CMETA_VALUE *operand, int last,
                                              JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_value_length(JINJA_CMETA_PROVIDER *provider,
                                             JINJA_CMETA_VALUE *operand,
                                             JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_iteration_next(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_ITERATION *iteration, JINJA_CMETA_VALUE *item, int *found);

JINJA_CMETA_STATUS jinja_batch_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand,
    const JINJA_CMETA_VALUE *width, const JINJA_CMETA_VALUE *fill, JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_materialize_list(JINJA_CMETA_PROVIDER *provider,
                                                 JINJA_CMETA_VALUE *operand,
                                                 JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_slicer_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, const JINJA_CMETA_VALUE *columns,
    const JINJA_CMETA_VALUE *fill, JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_slice_value(JINJA_CMETA_PROVIDER *provider,
                                            JINJA_CMETA_VALUE *base,
                                            const JINJA_CMETA_VALUE *bounds, size_t depth,
                                            JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_reverse_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_unique_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, const JINJA_CMETA_VALUE *case_value,
    const JINJA_CMETA_VALUE *attribute, JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_transform_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, JINJA_CMETA_EXPRESSION_KIND kind, JINJA_CMETA_VALUE *operand,
    const JINJA_CMETA_CALL_INPUT *input, JINJA_CMETA_VALUE *result);

void jinja_iterator_owner_destroy(JINJA_CMETA_ITERATOR_OWNER *owner);

#endif
