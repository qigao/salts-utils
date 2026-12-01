#ifndef JINJA_CMETA_SCOPE_H
#define JINJA_CMETA_SCOPE_H

#include "jinja_cmeta_executor.h"

/* The scope stack borrows activations from the render's canonical cell store. */
JINJA_CMETA_STATUS jinja_scope_enter(JINJA_CMETA_PROVIDER *provider);

JINJA_CMETA_STATUS jinja_scope_leave(JINJA_CMETA_PROVIDER *provider);

JINJA_CMETA_STATUS jinja_scope_initialize(JINJA_CMETA_PROVIDER *provider,
    size_t scope, JINJA_CMETA_ACTIVATION *parent);

size_t jinja_scope_index(const JINJA_CMETA_PROVIDER *provider,
    size_t pc, JINJA_CMETA_SCOPE_PART part);

JINJA_CMETA_STATUS jinja_scope_load(JINJA_CMETA_PROVIDER *provider,
    size_t scope, JINJA_CMETA_ACTIVATION *activation);

JINJA_CMETA_STATUS jinja_scope_at(JINJA_CMETA_PROVIDER *provider,
    size_t pc, JINJA_CMETA_SCOPE_PART part, JINJA_CMETA_ACTIVATION *parent);

const JINJA_CMETA_VALUE *jinja_binding_find(JINJA_CMETA_PROVIDER *provider, vstr name);

JINJA_CMETA_STATUS jinja_binding_write(JINJA_CMETA_PROVIDER *provider, vstr name,
    const JINJA_CMETA_VALUE *value);

JINJA_CMETA_STATUS jinja_loop_bind(JINJA_CMETA_PROVIDER *provider, JINJA_CMETA_NODE *node);

JINJA_CMETA_STATUS jinja_namespace_guard(JINJA_CMETA_PROVIDER *provider, size_t pc);

JINJA_CMETA_STATUS jinja_unpack_assignment(JINJA_CMETA_PROVIDER *provider,
    size_t *pc, JINJA_CMETA_VALUE *value);

JINJA_CMETA_STATUS jinja_assignment_result(JINJA_CMETA_PROVIDER *provider,
    size_t *pc, size_t depth, JINJA_CMETA_VALUE *value);

JINJA_CMETA_STATUS jinja_with_begin(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, size_t *pc);

JINJA_CMETA_STATUS jinja_module_export(JINJA_CMETA_TEMPLATE_INSTANCE *instance,
    vstr name, JINJA_CMETA_VALUE *value);

JINJA_CMETA_STATUS jinja_context_derive(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_CONTEXT **result);

JINJA_CMETA_STATUS jinja_macro_parameters(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_FUNCTION *function, const JINJA_CMETA_CALL_INPUT *input);

#endif
