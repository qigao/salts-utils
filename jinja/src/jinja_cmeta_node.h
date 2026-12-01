#ifndef JINJA_CMETA_NODE_H
#define JINJA_CMETA_NODE_H

#include "jinja_cmeta_executor.h"

/* The render owns the fixed-address nodes and collection cursors. */
JINJA_CMETA_NODE *jinja_provider_node(JINJA_CMETA_PROVIDER *provider, const void *object,
    const cmeta_data_desc *desc, JINJA_CMETA_NODE *parent);

JINJA_CMETA_NODE *jinja_provider_value_node(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *value, JINJA_CMETA_NODE *context);

JINJA_CMETA_STATUS jinja_resolve_path(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, vstr path, JINJA_CMETA_NODE *result, int *found);

JINJA_CMETA_STATUS jinja_value_truthy(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *value, int *result);

JINJA_CMETA_NODE *jinja_nearest_loop_node(JINJA_CMETA_NODE *context);

JINJA_CMETA_NODE *jinja_loop_project(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *value, JINJA_CMETA_NODE *context, size_t opener,
    size_t recursive_depth);

JINJA_CMETA_NODE *jinja_iteration_child_at(JINJA_CMETA_NODE *node, unsigned index,
    JINJA_CMETA_PROVIDER *provider);

JINJA_CMETA_NODE *jinja_loop_advance(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *sequence);

JINJA_CMETA_STATUS jinja_loop_attribute(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *sequence, vstr name, JINJA_CMETA_VALUE *result);

void jinja_node_iteration_destroy(JINJA_CMETA_PROVIDER *provider);

#endif
