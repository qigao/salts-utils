#ifndef JINJA_CMETA_OUTPUT_H
#define JINJA_CMETA_OUTPUT_H

#include "jinja_cmeta_executor.h"

/* Temporary string construction borrows the render owner and retains pending
 * byte charges until finish publishes the completed value or destroys it. */
typedef struct JINJA_CMETA_STRING_OUTPUT {
  JINJA_CMETA_PROVIDER *provider;
  JINJA_CMETA_TEXT bytes;
} JINJA_CMETA_STRING_OUTPUT;

/* Canonical representation, serialization and render-output services. */
int jinja_output_suppressed(const JINJA_CMETA_PROVIDER *provider);

int jinja_dump(void *opaque_node, int (*out_fn)(const char *, size_t, void *),
                      void *renderer_data, void *provider_data);

int jinja_output_verbatim(const char *text, size_t size, void *opaque);

int jinja_output_escaped(const char *text, size_t size, void *opaque);

JINJA_CMETA_STATUS jinja_string_value(JINJA_CMETA_PROVIDER *provider,
                                            JINJA_CMETA_VALUE *operand,
                                            JINJA_CMETA_VALUE *value);

JINJA_CMETA_STATUS jinja_pprint_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, JINJA_CMETA_VALUE *result);

JINJA_CMETA_STATUS jinja_tojson_value(JINJA_CMETA_PROVIDER *provider,
                                             JINJA_CMETA_VALUE *operand,
                                             const JINJA_CMETA_VALUE *indent_value,
                                             JINJA_CMETA_VALUE *result);

int jinja_string_write(const char *text, size_t size, void *opaque);

JINJA_CMETA_STATUS jinja_string_finish(JINJA_CMETA_STRING_OUTPUT *output,
    JINJA_CMETA_STATUS status, JINJA_CMETA_VALUE *result);

JINJA_CMETA_RENDER_OPTIONS jinja_render_options(const JINJA_CMETA_RENDER_OPTIONS *options);

JINJA_CMETA_STATUS jinja_safety_value(JINJA_CMETA_PROVIDER *provider,
                                             JINJA_CMETA_VALUE *operand,
                                             JINJA_CMETA_EXPRESSION_KIND kind,
                                             JINJA_CMETA_VALUE *value);

JINJA_CMETA_STATUS jinja_markup_concat(JINJA_CMETA_PROVIDER *provider,
                                               JINJA_CMETA_VALUE *left,
                                               JINJA_CMETA_VALUE *right,
                                               JINJA_CMETA_VALUE *result);

int jinja_concat_write(const char *text, size_t size, void *opaque);

JINJA_CMETA_STATUS jinja_concat_values(JINJA_CMETA_PROVIDER *provider,
                                              JINJA_CMETA_VALUE *left, JINJA_CMETA_VALUE *right,
                                              JINJA_CMETA_VALUE *result);

int jinja_html_write(const char *text, size_t size,
                            int (*write)(const char *, size_t, void *), void *opaque);

int jinja_string_bytes_fit(const JINJA_CMETA_PROVIDER *provider, size_t size);

JINJA_CMETA_STATUS jinja_dump_value_repr(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *value, size_t depth,
    int (*out_fn)(const char *, size_t, void *), void *renderer_data);

void jinja_output_owner_destroy(JINJA_CMETA_OUTPUT_OWNER *output);

#endif
