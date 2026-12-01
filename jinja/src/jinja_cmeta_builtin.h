#ifndef JINJA_CMETA_BUILTIN_H
#define JINJA_CMETA_BUILTIN_H

#include "jinja_cmeta_executor.h"

/* Canonical groupby tuple identity shared with attribute lookup. */
extern const char jinja_groupby_identity;

/* Evaluated builtin calls, arithmetic collection/string operations and the
 * shared HTML encoder. Direct and lazy calls enter the same dispatch. */
JINJA_CMETA_STATUS jinja_repeat_collection(JINJA_CMETA_PROVIDER *provider,
                                                  const JINJA_CMETA_VALUE *sequence,
                                                  const JINJA_CMETA_VALUE *multiplier,
                                                  JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_add_collections(JINJA_CMETA_PROVIDER *provider,
                                                const JINJA_CMETA_VALUE *left,
                                                const JINJA_CMETA_VALUE *right,
                                                JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_safety_value(JINJA_CMETA_PROVIDER *provider,
                                             JINJA_CMETA_VALUE *operand,
                                             JINJA_CMETA_EXPRESSION_KIND kind,
                                             JINJA_CMETA_VALUE *value);

JINJA_CMETA_STATUS jinja_markup_concat(JINJA_CMETA_PROVIDER *provider,
                                               JINJA_CMETA_VALUE *left,
                                               JINJA_CMETA_VALUE *right,
                                               JINJA_CMETA_VALUE *result);

int jinja_concat_write(const char *text, size_t size, void *opaque);

JINJA_CMETA_STATUS jinja_repeat_string(JINJA_CMETA_PROVIDER *provider,
                                              const JINJA_CMETA_VALUE *sequence,
                                              const JINJA_CMETA_VALUE *multiplier,
                                              JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_capitalize_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_title_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_concat_values(JINJA_CMETA_PROVIDER *provider,
                                              JINJA_CMETA_VALUE *left, JINJA_CMETA_VALUE *right,
                                              JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_format_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *format, const JINJA_CMETA_VALUE *arguments, JINJA_CMETA_VALUE *result);

int jinja_html_write(const char *text, size_t size,
                            int (*write)(const char *, size_t, void *), void *opaque);

JINJA_CMETA_STATUS jinja_attribute_parts(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *attribute, JINJA_CMETA_VALUE *parts);

JINJA_CMETA_STATUS jinja_project_attribute(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *parts, const JINJA_CMETA_VALUE *default_value, JINJA_CMETA_VALUE *item);

JINJA_CMETA_STATUS jinja_case_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, unicode_case_mode mode, JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_apply_filter(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, JINJA_CMETA_EXPRESSION_KIND kind, vstr name,
    JINJA_CMETA_VALUE *operand,
    const JINJA_CMETA_CALL_INPUT *input, JINJA_CMETA_VALUE *value);

JINJA_CMETA_STATUS jinja_apply_test(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_TEST_KIND kind, vstr name, JINJA_CMETA_VALUE *operand,
    const JINJA_CMETA_CALL_INPUT *input, size_t depth, JINJA_CMETA_VALUE *value);

#endif
