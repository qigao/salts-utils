#ifndef JINJA_CMETA_BORROW_H
#define JINJA_CMETA_BORROW_H

#include "jinja_cmeta_value.h"
#include "jinja_cmeta_scalar.h"
#include "jinja_cmeta_text.h"
#include <cmeta/object_scope.h>

/* Native access only. Callers supply the render's string limit and reusable
 * field-name scratch/ledger; borrowed descriptors and objects remain owned by
 * the original render input. No Jinja policy or executor state lives here. */
int jinja_is_collection_desc(const cmeta_data_desc *desc);

int jinja_is_sequence_desc(const cmeta_data_desc *desc);

JINJA_CMETA_STATUS jinja_borrow_status(cmeta_status status);

JINJA_CMETA_STATUS jinja_collection_borrow_begin(
    JINJA_CMETA_BORROWED_VIEW node, cmeta_data_collection_borrow_cursor *cursor);

JINJA_CMETA_STATUS jinja_collection_length(
    JINJA_CMETA_BORROWED_VIEW node, size_t *count);

JINJA_CMETA_STATUS jinja_collection_element_at(
    JINJA_CMETA_BORROWED_VIEW node, size_t index, const void **element,
    const cmeta_data_desc **element_data, size_t *length);

int jinja_is_map_desc(const cmeta_data_desc *desc);

JINJA_CMETA_STATUS jinja_map_raw_length(
    JINJA_CMETA_BORROWED_VIEW node, size_t *count);

JINJA_CMETA_STATUS jinja_map_entry_at(
    JINJA_CMETA_BORROWED_VIEW node, size_t index,
    const void **key, const cmeta_data_desc **key_data,
    const void **value, const cmeta_data_desc **value_data,
    size_t *length);

JINJA_CMETA_STATUS jinja_object_field_read(JINJA_CMETA_TEXT *name_scratch, JINJA_CMETA_MEMORY *memory,
    const cmeta_object_ref *object, vstr name, const cmeta_data_desc **out_desc,
    const void **out_value, int *found);

JINJA_CMETA_STATUS jinja_struct_field_read(JINJA_CMETA_TEXT *name_scratch, JINJA_CMETA_MEMORY *memory,
    JINJA_CMETA_BORROWED_VIEW parent, vstr name, const cmeta_data_desc **out_desc,
    const void **out_value, int *found);

JINJA_CMETA_STATUS jinja_read_signed(JINJA_CMETA_BORROWED_VIEW node, int64_t *out);

JINJA_CMETA_STATUS jinja_read_unsigned(JINJA_CMETA_BORROWED_VIEW node, uint64_t *out);

JINJA_CMETA_STATUS jinja_read_float(JINJA_CMETA_BORROWED_VIEW node, double *out);

JINJA_CMETA_STATUS jinja_scalar_from_borrowed(size_t max_string_bytes,
                                                 JINJA_CMETA_BORROWED_VIEW node,
                                                 JINJA_CMETA_SCALAR *scalar);

#endif
