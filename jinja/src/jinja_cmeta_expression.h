#ifndef JINJA_CMETA_EXPRESSION_H
#define JINJA_CMETA_EXPRESSION_H

#include "jinja_cmeta_executor.h"

/* Evaluated expression and callable operations share the active render owner,
 * lexical activation, identity allocator and call workspace. Only the template
 * executor enters macro bodies and recursive loop bodies. */
JINJA_CMETA_STATUS jinja_global_value(JINJA_CMETA_PROVIDER *provider,
    vstr name, JINJA_CMETA_VALUE *value);

JINJA_CMETA_STATUS jinja_host_call_value(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *source, JINJA_CMETA_CALL_VALUE *destination);

JINJA_CMETA_STATUS jinja_expression_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, size_t index, size_t depth, JINJA_CMETA_VALUE *value);

JINJA_CMETA_STATUS jinja_program_value(JINJA_CMETA_PROVIDER *provider,
                                               JINJA_CMETA_NODE *context,
                                               const JINJA_CMETA_INSTRUCTION *instruction,
                                               JINJA_CMETA_VALUE *value);

JINJA_CMETA_STATUS jinja_lookup_item(JINJA_CMETA_PROVIDER *provider,
                                            const JINJA_CMETA_VALUE *base,
                                            const JINJA_CMETA_VALUE *key, size_t depth,
                                            JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_lookup_struct_item(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_BORROWED_VIEW base, vstr name, JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_invoke_host_function(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_CALLABLE *callable, const JINJA_CMETA_CALL_INPUT *input,
    const JINJA_CMETA_VALUE *leading, JINJA_CMETA_VALUE *value);

JINJA_CMETA_STATUS jinja_build_mapping(JINJA_CMETA_PROVIDER *provider,
    const vstr *keywords, size_t count,
    JINJA_CMETA_EXPRESSION_KIND kind, size_t positional,
    JINJA_CMETA_VALUE *value, JINJA_CMETA_VALUE *arguments);

#endif
