#ifndef JINJA_CMETA_RUNTIME_INTERNAL_H
#define JINJA_CMETA_RUNTIME_INTERNAL_H

#include "jinja_cmeta_runtime.h"
#include "jinja_cmeta_memory.h"

struct JINJA_CMETA_RUNTIME_CONFIG {
  size_t max_cells;
  size_t max_activations;
  size_t max_values;
};

/* Canonical internal streaming entry. All public rendering paths share it.
 * A supplied ledger remains owned by the caller through render cleanup. */
JINJA_CMETA_STATUS jinja_cmeta_render_internal(
    const JINJA_CMETA_TEMPLATE *templ, const cmeta_data_desc *root_desc, const void *root,
    const JINJA_CMETA_RENDER_OPTIONS *options, const JINJA_CMETA_RENDERER *renderer,
    void *renderer_data, const JINJA_CMETA_RUNTIME_CONFIG *config,
    JINJA_CMETA_MEMORY *memory, JINJA_CMETA_ERROR *error);

#endif
