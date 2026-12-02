#include "jinja_cmeta_borrow.h"

#include <limits.h>
#include <string.h>

int jinja_is_collection_desc(const cmeta_data_desc *desc) {
  return cmeta_data_desc_valid(desc) &&
         (desc->kind == CMETA_DATA_SEQUENCE || desc->kind == CMETA_DATA_SET) &&
         cmeta_data_collection_ops_of(desc) != NULL;
}

int jinja_is_sequence_desc(const cmeta_data_desc *desc) {
  return jinja_is_collection_desc(desc) && desc->kind == CMETA_DATA_SEQUENCE;
}

JINJA_CMETA_STATUS jinja_borrow_status(cmeta_status status) {
  switch (status) {
  case CMETA_OK:
    return JINJA_CMETA_OK;
  case CMETA_TRAIT_MISSING:
    return JINJA_CMETA_ERR_UNSUPPORTED;
  case CMETA_CAPACITY_EXCEEDED:
    return JINJA_CMETA_ERR_CAPACITY;
  default:
    return JINJA_CMETA_ERR_METADATA;
  }
}

JINJA_CMETA_STATUS jinja_collection_borrow_begin(
    JINJA_CMETA_BORROWED_VIEW node, cmeta_data_collection_borrow_cursor *cursor) {
  cmeta_status status;
  if (node.object == NULL || cursor == NULL ||
      !jinja_is_collection_desc(node.desc))
    return JINJA_CMETA_ERR_METADATA;
  status = cmeta_data_collection_borrow_begin(node.desc, node.object, cursor);
  return jinja_borrow_status(status);
}

JINJA_CMETA_STATUS jinja_collection_length(
    JINJA_CMETA_BORROWED_VIEW node, size_t *count) {
  cmeta_data_collection_borrow_cursor cursor = {0};
  cmeta_status status;
  JINJA_CMETA_STATUS mapped;
  if (count == NULL) return JINJA_CMETA_ERR_INVALID_ARGUMENT;
  mapped = jinja_collection_borrow_begin(node, &cursor);
  if (mapped != JINJA_CMETA_OK) return mapped;
  status = cmeta_data_collection_borrow_size(&cursor, count);
  return jinja_borrow_status(status);
}

JINJA_CMETA_STATUS jinja_collection_element_at(
    JINJA_CMETA_BORROWED_VIEW node, size_t index, const void **element,
    const cmeta_data_desc **element_data, size_t *length) {
  cmeta_data_collection_borrow_cursor cursor = {0};
  const void *item = NULL;
  size_t count = 0u;
  size_t i;
  cmeta_gen_status generated;
  JINJA_CMETA_STATUS status;

  if (element == NULL || element_data == NULL)
    return JINJA_CMETA_ERR_INVALID_ARGUMENT;
  *element = NULL;
  *element_data = NULL;
  status = jinja_collection_borrow_begin(node, &cursor);
  if (status != JINJA_CMETA_OK) return status;
  status = jinja_borrow_status(
      cmeta_data_collection_borrow_size(&cursor, &count));
  if (status != JINJA_CMETA_OK) return status;
  if (length != NULL) *length = count;
  if (index >= count) return JINJA_CMETA_OK;

  for (i = 0u; i <= index; ++i) {
    generated = cmeta_data_collection_borrow_next(&cursor, &item);
    if (generated == CMETA_GEN_MUTATED) return JINJA_CMETA_ERR_METADATA;
    if (generated == CMETA_GEN_ERROR || generated == CMETA_GEN_DONE ||
        item == NULL)
      return JINJA_CMETA_ERR_METADATA;
  }
  *element = item;
  *element_data = cursor.element;
  return JINJA_CMETA_OK;
}

int jinja_is_map_desc(const cmeta_data_desc *desc) {
  return cmeta_data_desc_valid(desc) && desc->kind == CMETA_DATA_MAP &&
         cmeta_data_map_ops_of(desc) != NULL;
}

static JINJA_CMETA_STATUS jinja_map_borrow_begin(
    JINJA_CMETA_BORROWED_VIEW node, cmeta_data_map_borrow_cursor *cursor) {
  cmeta_status status;
  if (node.object == NULL || cursor == NULL ||
      !jinja_is_map_desc(node.desc))
    return JINJA_CMETA_ERR_METADATA;
  status = cmeta_data_map_borrow_begin(node.desc, node.object, cursor);
  return jinja_borrow_status(status);
}

JINJA_CMETA_STATUS jinja_map_raw_length(
    JINJA_CMETA_BORROWED_VIEW node, size_t *count) {
  cmeta_data_map_borrow_cursor cursor = {0};
  JINJA_CMETA_STATUS status;
  if (count == NULL) return JINJA_CMETA_ERR_INVALID_ARGUMENT;
  status = jinja_map_borrow_begin(node, &cursor);
  if (status != JINJA_CMETA_OK) return status;
  return jinja_borrow_status(cmeta_data_map_borrow_size(&cursor, count));
}

JINJA_CMETA_STATUS jinja_map_entry_at(
    JINJA_CMETA_BORROWED_VIEW node, size_t index,
    const void **key, const cmeta_data_desc **key_data,
    const void **value, const cmeta_data_desc **value_data,
    size_t *length) {
  cmeta_data_map_borrow_cursor cursor = {0};
  const void *entry_key = NULL;
  const void *entry_value = NULL;
  size_t count = 0u;
  size_t i;
  cmeta_gen_status generated;
  JINJA_CMETA_STATUS status;

  if (key == NULL || key_data == NULL || value == NULL || value_data == NULL)
    return JINJA_CMETA_ERR_INVALID_ARGUMENT;
  *key = NULL;
  *key_data = NULL;
  *value = NULL;
  *value_data = NULL;
  status = jinja_map_borrow_begin(node, &cursor);
  if (status != JINJA_CMETA_OK) return status;
  status = jinja_borrow_status(cmeta_data_map_borrow_size(&cursor, &count));
  if (status != JINJA_CMETA_OK) return status;
  if (length != NULL) *length = count;
  if (index >= count) return JINJA_CMETA_OK;

  for (i = 0u; i <= index; ++i) {
    generated = cmeta_data_map_borrow_next(&cursor, &entry_key, &entry_value);
    if (generated == CMETA_GEN_MUTATED) return JINJA_CMETA_ERR_METADATA;
    if (generated == CMETA_GEN_ERROR || generated == CMETA_GEN_DONE ||
        entry_key == NULL || entry_value == NULL)
      return JINJA_CMETA_ERR_METADATA;
  }
  *key = entry_key;
  *key_data = cursor.key;
  *value = entry_value;
  *value_data = cursor.value;
  return (*key_data != NULL && *value_data != NULL)
             ? JINJA_CMETA_OK
             : JINJA_CMETA_ERR_METADATA;
}

JINJA_CMETA_STATUS jinja_object_field_read(JINJA_CMETA_TEXT *name_scratch, JINJA_CMETA_MEMORY *memory,
    const cmeta_object_ref *object, vstr name, const cmeta_data_desc **out_desc,
    const void **out_value, int *found) {
  cmeta_object_field_binding binding = CMETA_OBJECT_FIELD_BINDING_INIT;
  const cmeta_data_struct_shape *shape;
  const char *field_name;
  cmeta_status status;

  if (name_scratch == NULL || memory == NULL || !cmeta_object_ref_valid(object) || out_desc == NULL ||
      out_value == NULL || found == NULL || !vstr_is_valid(name) ||
      object->data->kind != CMETA_DATA_STRUCT)
    return JINJA_CMETA_ERR_METADATA;
  *out_desc = NULL;
  *out_value = NULL;
  *found = 0;
  if (name.len == 0u || memchr(name.data, '\0', name.len) != NULL) return JINJA_CMETA_OK;

  if (name_scratch->bytes == NULL) {
    JINJA_CMETA_STATUS text_status =
        jinja_cmeta_text_init(name_scratch, memory);
    if (text_status != JINJA_CMETA_OK) return text_status;
  }
  {
    JINJA_CMETA_STATUS text_status =
        jinja_cmeta_text_resize(name_scratch, name.len);
    if (text_status != JINJA_CMETA_OK) return text_status;
  }
  memcpy(jinja_cmeta_text_mutable(name_scratch), name.data, name.len);
  field_name = jinja_cmeta_text_data(name_scratch);

  status = cmeta_object_field_bind(object, field_name, &binding);
  if (status != CMETA_OK) {
    /* INVALID_ARGUMENT also represents a missing field. Ask the canonical
     * descriptor query only on this failure path to preserve that distinction
     * from malformed storage or a rejected fixed-field admission. */
    shape = (const cmeta_data_struct_shape *)object->data->shape;
    if (status == CMETA_INVALID_ARGUMENT &&
        cmeta_data_struct_find_field(shape, field_name) == NULL)
      return JINJA_CMETA_OK;
    return JINJA_CMETA_ERR_METADATA;
  }
  status = cmeta_object_field_read_admitted(&binding, out_value);
  if (status == CMETA_OK) {
    *out_desc = binding.field->value;
    *found = 1;
  }
  return status == CMETA_OK ? JINJA_CMETA_OK : JINJA_CMETA_ERR_METADATA;
}

JINJA_CMETA_STATUS jinja_struct_field_read(JINJA_CMETA_TEXT *name_scratch, JINJA_CMETA_MEMORY *memory,
    JINJA_CMETA_BORROWED_VIEW parent, vstr name, const cmeta_data_desc **out_desc,
    const void **out_value, int *found) {
  cmeta_object_ref object = CMETA_OBJECT_REF_INIT;
  cmeta_cleanup cleanup = CMETA_CLEANUP_INIT;
  JINJA_CMETA_STATUS result;
  cmeta_status status;

  if (name_scratch == NULL || memory == NULL || out_desc == NULL || out_value == NULL ||
      found == NULL || !vstr_is_valid(name) || parent.object == NULL ||
      !cmeta_data_desc_valid(parent.desc) || parent.desc->kind != CMETA_DATA_STRUCT)
    return JINJA_CMETA_ERR_METADATA;

  status = cmeta_object_borrow(&object, (void *)parent.object, parent.desc, NULL);
  if (status != CMETA_OK) return JINJA_CMETA_ERR_METADATA;
  status = cmeta_cleanup_object(&cleanup, &object);
  if (status != CMETA_OK) {
    cmeta_object_release(&object);
    return JINJA_CMETA_ERR_METADATA;
  }
  result = jinja_object_field_read(
      name_scratch, memory, &object, name, out_desc, out_value, found);
  cmeta_cleanup_run(&cleanup);
  return result;
}



JINJA_CMETA_STATUS jinja_read_signed(JINJA_CMETA_BORROWED_VIEW node, int64_t *out) {
  const cmeta_data_integer_shape *shape = (const cmeta_data_integer_shape *)node.desc->shape;
  if (shape == NULL || node.desc->storage_type == NULL ||
      shape->bits != node.desc->storage_type->size * CHAR_BIT)
    return JINJA_CMETA_ERR_METADATA;
  switch (shape->bits) {
  case 8u: {
    int8_t value;
    memcpy(&value, node.object, sizeof(value));
    *out = value;
    return JINJA_CMETA_OK;
  }
  case 16u: {
    int16_t value;
    memcpy(&value, node.object, sizeof(value));
    *out = value;
    return JINJA_CMETA_OK;
  }
  case 32u: {
    int32_t value;
    memcpy(&value, node.object, sizeof(value));
    *out = value;
    return JINJA_CMETA_OK;
  }
  case 64u:
    memcpy(out, node.object, sizeof(*out));
    return JINJA_CMETA_OK;
  }
  return JINJA_CMETA_ERR_METADATA;
}

JINJA_CMETA_STATUS jinja_read_unsigned(JINJA_CMETA_BORROWED_VIEW node, uint64_t *out) {
  const cmeta_data_integer_shape *shape = (const cmeta_data_integer_shape *)node.desc->shape;
  if (shape == NULL || node.desc->storage_type == NULL ||
      shape->bits != node.desc->storage_type->size * CHAR_BIT)
    return JINJA_CMETA_ERR_METADATA;
  switch (shape->bits) {
  case 8u: {
    uint8_t value;
    memcpy(&value, node.object, sizeof(value));
    *out = value;
    return JINJA_CMETA_OK;
  }
  case 16u: {
    uint16_t value;
    memcpy(&value, node.object, sizeof(value));
    *out = value;
    return JINJA_CMETA_OK;
  }
  case 32u: {
    uint32_t value;
    memcpy(&value, node.object, sizeof(value));
    *out = value;
    return JINJA_CMETA_OK;
  }
  case 64u:
    memcpy(out, node.object, sizeof(*out));
    return JINJA_CMETA_OK;
  }
  return JINJA_CMETA_ERR_METADATA;
}

JINJA_CMETA_STATUS jinja_read_float(JINJA_CMETA_BORROWED_VIEW node, double *out) {
  const cmeta_data_float_shape *shape = (const cmeta_data_float_shape *)node.desc->shape;
  if (shape == NULL || node.desc->storage_type == NULL ||
      shape->bits != node.desc->storage_type->size * CHAR_BIT)
    return JINJA_CMETA_ERR_METADATA;
  if (shape->bits == 32u) {
    float value;
    memcpy(&value, node.object, sizeof(value));
    *out = value;
    return JINJA_CMETA_OK;
  }
  if (shape->bits == 64u) {
    memcpy(out, node.object, sizeof(*out));
    return JINJA_CMETA_OK;
  }
  return JINJA_CMETA_ERR_METADATA;
}

JINJA_CMETA_STATUS jinja_scalar_from_borrowed(size_t max_string_bytes,
                                                 JINJA_CMETA_BORROWED_VIEW node,
                                                 JINJA_CMETA_SCALAR *scalar) {
  if (scalar == NULL || node.object == NULL ||
      !cmeta_data_desc_valid(node.desc))
    return JINJA_CMETA_ERR_METADATA;
  *scalar = (JINJA_CMETA_SCALAR){0};
  switch (node.desc->kind) {
  case CMETA_DATA_BOOL:
    scalar->kind = JINJA_CMETA_SCALAR_BOOL;
    memcpy(&scalar->boolean, node.object, sizeof(scalar->boolean));
    return JINJA_CMETA_OK;
  case CMETA_DATA_SINT:
    scalar->kind = JINJA_CMETA_SCALAR_SINT;
    return jinja_read_signed(node, &scalar->sint);
  case CMETA_DATA_UINT:
    scalar->kind = JINJA_CMETA_SCALAR_UINT;
    return jinja_read_unsigned(node, &scalar->uint);
  case CMETA_DATA_FLOAT:
    scalar->kind = JINJA_CMETA_SCALAR_FLOAT;
    return jinja_read_float(node, &scalar->floating);
  case CMETA_DATA_STRING: {
    cmeta_status status = cmeta_data_buffer_read(
        node.desc, node.object, max_string_bytes, &scalar->data, &scalar->size);
    if (status == CMETA_CAPACITY_EXCEEDED) return JINJA_CMETA_ERR_CAPACITY;
    if (status != CMETA_OK) return JINJA_CMETA_ERR_METADATA;
    scalar->kind = JINJA_CMETA_SCALAR_STRING;
    return JINJA_CMETA_OK;
  }
  default:
    return JINJA_CMETA_ERR_RENDER;
  }
}
