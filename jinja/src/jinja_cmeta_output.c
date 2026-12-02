#include "jinja_cmeta_output.h"
#include "jinja_cmeta_node.h"
#include "jinja_cmeta_runtime_internal.h"
#include "jinja_cmeta_value_ops.h"
#include "jinja_cmeta_borrow.h"
#include "jinja_cmeta_iterator.h"
#include "jinja_float.h"

#include <cmeta/object_scope.h>
#include <limits.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char jinja_template_reference_repr[] = "<TemplateReference None>";

int jinja_output_suppressed(const JINJA_CMETA_PROVIDER *provider) {
  for (const JINJA_CMETA_OUTPUT_GUARD *guard = provider->output_guard;
       guard != NULL; guard = guard->previous)
    if (guard->suppress && guard->capture_depth == provider->capture_depth) return 1;
  return 0;
}

int jinja_string_bytes_fit(const JINJA_CMETA_PROVIDER *provider, size_t size) {
  return provider->shared.output.slice_byte_count <= provider->shared.semantics.max_string_bytes &&
      provider->shared.output.pending_string_bytes <= provider->shared.semantics.max_string_bytes - provider->shared.output.slice_byte_count &&
      size <= provider->shared.semantics.max_string_bytes - provider->shared.output.slice_byte_count - provider->shared.output.pending_string_bytes;
}

static JINJA_CMETA_STATUS jinja_repr_write(JINJA_CMETA_PROVIDER *provider,
                                           int (*out_fn)(const char *, size_t, void *),
                                           void *renderer_data, const char *text, size_t size) {
  if (provider == NULL || out_fn == NULL || (size != 0u && text == NULL))
    return JINJA_CMETA_ERR_RENDER;
  if (size != 0u && out_fn(text, size, renderer_data) != 0) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
    return JINJA_CMETA_ERR_RENDER;
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_dump_string_repr(JINJA_CMETA_PROVIDER *provider, vstr value,
                                                 int (*out_fn)(const char *, size_t, void *),
                                                 void *renderer_data) {
  char quote = '\'';
  size_t chunk_start = 0u;
  size_t i;
  int has_single = 0;
  int has_double = 0;

  if (!vstr_is_valid(value)) return JINJA_CMETA_ERR_RENDER;
  for (i = 0u; i < value.len; ++i) {
    has_single |= value.data[i] == '\'';
    has_double |= value.data[i] == '"';
  }
  if (has_single && !has_double) quote = '"';
  if (jinja_repr_write(provider, out_fn, renderer_data, &quote, 1u) != JINJA_CMETA_OK)
    return JINJA_CMETA_ERR_RENDER;

  for (i = 0u; i < value.len; ++i) {
    const unsigned char byte = (unsigned char)value.data[i];
    const char *escape = NULL;
    size_t escape_size = 0u;
    char escaped_byte[4];

    if (value.data[i] == quote) {
      escaped_byte[0] = '\\';
      escaped_byte[1] = quote;
      escape = escaped_byte;
      escape_size = 2u;
    } else if (value.data[i] == '\\') {
      escape = "\\\\";
      escape_size = 2u;
    } else if (value.data[i] == '\n') {
      escape = "\\n";
      escape_size = 2u;
    } else if (value.data[i] == '\r') {
      escape = "\\r";
      escape_size = 2u;
    } else if (value.data[i] == '\t') {
      escape = "\\t";
      escape_size = 2u;
    } else if (byte < 0x20u || byte == 0x7fu) {
      static const char hexadecimal[] = "0123456789abcdef";
      escaped_byte[0] = '\\';
      escaped_byte[1] = 'x';
      escaped_byte[2] = hexadecimal[byte >> 4u];
      escaped_byte[3] = hexadecimal[byte & 0x0fu];
      escape = escaped_byte;
      escape_size = sizeof(escaped_byte);
    }
    if (escape == NULL) continue;
    if (i != chunk_start &&
        jinja_repr_write(provider, out_fn, renderer_data, value.data + chunk_start,
                         i - chunk_start) != JINJA_CMETA_OK)
      return JINJA_CMETA_ERR_RENDER;
    if (jinja_repr_write(provider, out_fn, renderer_data, escape, escape_size) != JINJA_CMETA_OK)
      return JINJA_CMETA_ERR_RENDER;
    chunk_start = i + 1u;
  }
  if (chunk_start != value.len &&
      jinja_repr_write(provider, out_fn, renderer_data, value.data + chunk_start,
                       value.len - chunk_start) != JINJA_CMETA_OK)
    return JINJA_CMETA_ERR_RENDER;
  return jinja_repr_write(provider, out_fn, renderer_data, &quote, 1u);
}

static JINJA_CMETA_STATUS jinja_dump_value_repr_impl(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *value, size_t depth,
    int (*out_fn)(const char *, size_t, void *), void *renderer_data);

JINJA_CMETA_STATUS jinja_dump_value_repr(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *value, size_t depth,
    int (*out_fn)(const char *, size_t, void *), void *renderer_data) {
  if (provider == NULL || value == NULL || provider->instance->templ == NULL)
    return JINJA_CMETA_ERR_RENDER;
  if (depth >= JINJA_CMETA_MAX_BLOCK_DEPTH) return JINJA_CMETA_ERR_CAPACITY;
  if (!jinja_value_is_container(value->kind) && value->kind != JINJA_CMETA_VALUE_NAMESPACE)
    return jinja_dump_value_repr_impl(provider, value, depth, out_fn, renderer_data);

  /* Only ancestors are recursive: sibling aliases and shallow copies retain
   * their complete repr. Frames borrow live caller values, with O(depth<=64)
   * identity lookup and no state surviving the synchronous output call. */
  size_t active_frames = 0u;
  for (const JINJA_CMETA_REPR_FRAME *ancestor = provider->shared.output.repr_frame;
       ancestor != NULL; ancestor = ancestor->parent) {
    ++active_frames;
    if (ancestor->value->kind != value->kind) continue;
    int same = 0;
    JINJA_CMETA_STATUS status = jinja_same_value(&provider->shared.semantics, ancestor->value, value, &same);
    if (status != JINJA_CMETA_OK) return status;
    if (same) {
      const char *marker = value->kind == JINJA_CMETA_VALUE_LIST ? "[...]"
          : value->kind == JINJA_CMETA_VALUE_TUPLE ? "(...)"
          : value->kind == JINJA_CMETA_VALUE_DICT ? "{...}" : "<Namespace {...}>";
      return jinja_repr_write(provider, out_fn, renderer_data, marker, strlen(marker));
    }
  }
  /* Lazy loop length may reenter repr with local depth zero. Bound the actual
   * active path before pushing; a recursion marker above needs no new frame. */
  if (active_frames >= JINJA_CMETA_MAX_BLOCK_DEPTH) return JINJA_CMETA_ERR_CAPACITY;
  const JINJA_CMETA_REPR_FRAME frame = {provider->shared.output.repr_frame, value};
  provider->shared.output.repr_frame = &frame;
  JINJA_CMETA_STATUS status = jinja_dump_value_repr_impl(provider, value, depth, out_fn, renderer_data);
  provider->shared.output.repr_frame = frame.parent;
  return status;
}

static JINJA_CMETA_STATUS jinja_dump_value_repr_impl(JINJA_CMETA_PROVIDER *provider,
                                                const JINJA_CMETA_VALUE *value, size_t depth,
                                                int (*out_fn)(const char *, size_t, void *),
                                                void *renderer_data) {
  JINJA_CMETA_SCALAR scalar;
  JINJA_CMETA_STATUS status;
  enum { JINJA_VALUE_REPR_CAPACITY = 96 };
  char buffer[JINJA_VALUE_REPR_CAPACITY];
  size_t size = 0u;

  if (value->kind == JINJA_CMETA_VALUE_TEMPLATE)
    return jinja_repr_write(provider, out_fn, renderer_data, jinja_template_reference_repr,
        sizeof(jinja_template_reference_repr) - 1u);
  if (value->kind == JINJA_CMETA_VALUE_MODULE) {
    if (value->instance == NULL || value->instance->module_state != JINJA_CMETA_MODULE_READY)
      return JINJA_CMETA_ERR_METADATA;
    static const char prefix[] = "<TemplateModule ";
    status = jinja_repr_write(provider, out_fn, renderer_data, prefix, sizeof(prefix) - 1u);
    if (status == JINJA_CMETA_OK)
      status = jinja_dump_string_repr(provider, value->instance->templ->name, out_fn, renderer_data);
    if (status == JINJA_CMETA_OK)
      status = jinja_repr_write(provider, out_fn, renderer_data, ">", 1u);
    return status;
  }
  if (value->kind == JINJA_CMETA_VALUE_MISSING) {
    static const char text[] = "missing";
    return jinja_repr_write(provider, out_fn, renderer_data, text, sizeof(text) - 1u);
  }
  if (value->kind == JINJA_CMETA_VALUE_LOOP) {
    JINJA_CMETA_VALUE length;
    status = jinja_loop_attribute(provider, value->loop, vstr_from_cstr("length"), &length);
    if (status != JINJA_CMETA_OK) return status;
    int written = snprintf(buffer, sizeof(buffer), "<LoopContext %zu/%lld>",
        value->loop->loop_current->loop_index + 1u, (long long)length.integer);
    if (written < 0 || (size_t)written >= sizeof(buffer)) return JINJA_CMETA_ERR_RENDER;
    return jinja_repr_write(provider, out_fn, renderer_data, buffer, (size_t)written);
  }
  if (value->kind == JINJA_CMETA_VALUE_CALLABLE) {
    if (value->callable.kind == 0) {
      static const char prefix[] = "<function ";
      status = jinja_repr_write(provider, out_fn, renderer_data, prefix, sizeof(prefix) - 1u);
      if (status == JINJA_CMETA_OK)
        status = jinja_repr_write(provider, out_fn, renderer_data,
            value->callable.host->name.data, value->callable.host->name.len);
      if (status == JINJA_CMETA_OK) status = jinja_repr_write(provider, out_fn, renderer_data, ">", 1u);
      return status;
    }
    const char *text;
    switch (value->callable.kind) {
    case JINJA_CMETA_EXPRESSION_MACRO: {
      if (value->callable.closure == NULL || value->callable.closure->instance == NULL ||
          value->callable.closure->function >= value->callable.closure->instance->templ->function_count)
        return JINJA_CMETA_ERR_METADATA;
      const JINJA_CMETA_TEMPLATE *templ = value->callable.closure->instance->templ;
      const JINJA_CMETA_FUNCTION *function = &templ->functions[value->callable.closure->function];
      static const char prefix[] = "<Macro ";
      static const char anonymous[] = "anonymous";
      status = jinja_repr_write(provider, out_fn, renderer_data, prefix, sizeof(prefix) - 1u);
      if (status == JINJA_CMETA_OK) {
        if (function->name_length == 0u)
          status = jinja_repr_write(provider, out_fn, renderer_data, anonymous, sizeof(anonymous) - 1u);
        else
          status = jinja_dump_string_repr(provider,
              vstr_from_buf(templ->program_strings + function->name_offset, function->name_length),
              out_fn, renderer_data);
      }
      if (status == JINJA_CMETA_OK) status = jinja_repr_write(provider, out_fn, renderer_data, ">", 1u);
      return status;
    }
    case JINJA_CMETA_EXPRESSION_RANGE: text = "<class 'range'>"; break;
    case JINJA_CMETA_EXPRESSION_DICT_CALL: text = "<class 'dict'>"; break;
    case JINJA_CMETA_EXPRESSION_NAMESPACE: text = "<class 'jinja2.utils.Namespace'>"; break;
    case JINJA_CMETA_EXPRESSION_CYCLER: text = "<class 'jinja2.utils.Cycler'>"; break;
    case JINJA_CMETA_EXPRESSION_JOINER: text = "<class 'jinja2.utils.Joiner'>"; break;
    /* Bound-method repr embeds a Python object address; no fabricated host identity. */
    default: return JINJA_CMETA_ERR_RENDER;
    }
    return jinja_repr_write(provider, out_fn, renderer_data, text, strlen(text));
  }
  if (value->kind == JINJA_CMETA_VALUE_NAMESPACE) {
    if (value->namespace_dict == NULL) return JINJA_CMETA_ERR_RENDER;
    static const char prefix[] = "<Namespace ";
    status = jinja_repr_write(provider, out_fn, renderer_data, prefix, sizeof(prefix) - 1u);
    if (status == JINJA_CMETA_OK)
      status = jinja_dump_value_repr(provider, value->namespace_dict, depth + 1u, out_fn, renderer_data);
    if (status == JINJA_CMETA_OK) status = jinja_repr_write(provider, out_fn, renderer_data, ">", 1u);
    return status;
  }
  if (value->kind == JINJA_CMETA_VALUE_RANGE) {
    int written;
    if (value->range.step == 1)
      written = snprintf(buffer, sizeof(buffer), "range(%lld, %lld)", (long long)value->range.start,
                         (long long)value->range.stop);
    else
      written =
          snprintf(buffer, sizeof(buffer), "range(%lld, %lld, %lld)", (long long)value->range.start,
                   (long long)value->range.stop, (long long)value->range.step);
    if (written < 0 || (size_t)written >= sizeof(buffer)) return JINJA_CMETA_ERR_RENDER;
    return jinja_repr_write(provider, out_fn, renderer_data, buffer, (size_t)written);
  }
  if (value->kind == JINJA_CMETA_VALUE_DICT) {
    size_t position;
    size_t written = 0u;
    status = jinja_repr_write(provider, out_fn, renderer_data, "{", 1u);
    for (position = 0u; status == JINJA_CMETA_OK && position < value->collection_item_count;
         ++position) {
      JINJA_CMETA_VALUE key;
      JINJA_CMETA_VALUE item;
      JINJA_CMETA_VALUE ignored;
      int first;
      int found = 0;

      status = jinja_dict_entry_is_first(&provider->shared.semantics, value, position, 0u, &first);
      if (status != JINJA_CMETA_OK || !first) continue;
      status = jinja_dict_entry_value(&provider->shared.semantics, value, position, 0u, &key, &ignored);
      if (status == JINJA_CMETA_OK)
        status = jinja_dict_lookup(&provider->shared.semantics, value, &key, 0u, &item, &found);
      if (status == JINJA_CMETA_OK && !found) status = JINJA_CMETA_ERR_RENDER;
      if (status == JINJA_CMETA_OK && written != 0u)
        status = jinja_repr_write(provider, out_fn, renderer_data, ", ", 2u);
      if (status == JINJA_CMETA_OK)
        status = jinja_dump_value_repr(provider, &key, depth + 1u, out_fn, renderer_data);
      if (status == JINJA_CMETA_OK)
        status = jinja_repr_write(provider, out_fn, renderer_data, ": ", 2u);
      if (status == JINJA_CMETA_OK)
        status = jinja_dump_value_repr(provider, &item, depth + 1u, out_fn, renderer_data);
      if (status == JINJA_CMETA_OK) ++written;
    }
    if (status == JINJA_CMETA_OK)
      status = jinja_repr_write(provider, out_fn, renderer_data, "}", 1u);
    return status;
  }
  if (jinja_value_is_collection(value->kind)) {
    const int tuple = value->kind == JINJA_CMETA_VALUE_TUPLE;
    size_t i;
    status = jinja_repr_write(provider, out_fn, renderer_data, tuple ? "(" : "[", 1u);
    for (i = 0u; status == JINJA_CMETA_OK && i < value->collection_item_count; ++i) {
      JINJA_CMETA_VALUE item;
      if (i != 0u) status = jinja_repr_write(provider, out_fn, renderer_data, ", ", 2u);
      if (status == JINJA_CMETA_OK)
        status = jinja_collection_item_value(&provider->shared.semantics, value, i, depth, &item);
      if (status == JINJA_CMETA_OK)
        status = jinja_dump_value_repr(provider, &item, depth + 1u, out_fn, renderer_data);
    }
    if (status == JINJA_CMETA_OK && tuple && value->collection_item_count == 1u)
      status = jinja_repr_write(provider, out_fn, renderer_data, ",", 1u);
    if (status == JINJA_CMETA_OK)
      status = jinja_repr_write(provider, out_fn, renderer_data, tuple ? ")" : "]", 1u);
    return status;
  }
  if (value->kind == JINJA_CMETA_VALUE_UNDEFINED)
    return jinja_repr_write(provider, out_fn, renderer_data, "Undefined", 9u);
  if (value->kind == JINJA_CMETA_VALUE_NONE)
    return jinja_repr_write(provider, out_fn, renderer_data, "None", 4u);

  status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, value, &scalar);
  if (status != JINJA_CMETA_OK) return status;
  switch (scalar.kind) {
  case JINJA_CMETA_SCALAR_BOOL:
    return jinja_repr_write(provider, out_fn, renderer_data, scalar.boolean ? "True" : "False",
                            scalar.boolean ? 4u : 5u);
  case JINJA_CMETA_SCALAR_SINT: {
    int written = snprintf(buffer, sizeof(buffer), "%lld", (long long)scalar.sint);
    if (written < 0 || (size_t)written >= sizeof(buffer)) return JINJA_CMETA_ERR_RENDER;
    size = (size_t)written;
    break;
  }
  case JINJA_CMETA_SCALAR_UINT: {
    int written = snprintf(buffer, sizeof(buffer), "%llu", (unsigned long long)scalar.uint);
    if (written < 0 || (size_t)written >= sizeof(buffer)) return JINJA_CMETA_ERR_RENDER;
    size = (size_t)written;
    break;
  }
  case JINJA_CMETA_SCALAR_FLOAT:
    if (!jinja_float_format(scalar.floating, buffer, sizeof(buffer), &size))
      return JINJA_CMETA_ERR_RENDER;
    break;
  case JINJA_CMETA_SCALAR_STRING: {
    const int markup = jinja_value_is_safe(value);
    if (markup) {
      static const char prefix[] = "Markup(";
      status = jinja_repr_write(provider, out_fn, renderer_data, prefix, sizeof(prefix) - 1u);
    }
    if (status == JINJA_CMETA_OK)
      status = jinja_dump_string_repr(provider, vstr_from_buf((const char *)scalar.data, scalar.size),
                                      out_fn, renderer_data);
    if (status == JINJA_CMETA_OK && markup)
      status = jinja_repr_write(provider, out_fn, renderer_data, ")", 1u);
    return status;
  }
  case JINJA_CMETA_SCALAR_NONE:
    return jinja_repr_write(provider, out_fn, renderer_data, "None", 4u);
  case JINJA_CMETA_SCALAR_UNDEFINED:
    return jinja_repr_write(provider, out_fn, renderer_data, "Undefined", 9u);
  }
  return jinja_repr_write(provider, out_fn, renderer_data, buffer, size);
}

int jinja_dump(void *opaque_node, int (*out_fn)(const char *, size_t, void *),
                      void *renderer_data, void *provider_data) {
  JINJA_CMETA_NODE *node = (JINJA_CMETA_NODE *)opaque_node;
  JINJA_CMETA_PROVIDER *provider = (JINJA_CMETA_PROVIDER *)provider_data;
  char buffer[64];
  int written = 0;

  if (node == NULL || out_fn == NULL || provider->shared.status != JINJA_CMETA_OK) return -1;
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_CYCLER ||
      node->expression_kind == JINJA_CMETA_EXPRESSION_JOINER) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
    return -1;
  }
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_SELF) {
    return out_fn(jinja_template_reference_repr, sizeof(jinja_template_reference_repr) - 1u, renderer_data);
  }
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_MODULE) {
    if (node->instance == NULL || node->instance->module_state != JINJA_CMETA_MODULE_READY) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
      return -1;
    }
    return out_fn(node->instance->module_body.data, node->instance->module_body.len, renderer_data);
  }
  if (node->is_loop_object || node->is_missing) {
    JINJA_CMETA_VALUE value = jinja_value_from_node(node);
    JINJA_CMETA_STATUS status = jinja_dump_value_repr(provider, &value, 0u, out_fn, renderer_data);
    if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
    return status == JINJA_CMETA_OK ? 0 : -1;
  }
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_NAMESPACE ||
      node->expression_kind == JINJA_CMETA_EXPRESSION_CALL) {
    JINJA_CMETA_VALUE value = jinja_value_from_node(node);
    JINJA_CMETA_STATUS status = jinja_dump_value_repr(provider, &value, 0u, out_fn, renderer_data);
    if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
    return status == JINJA_CMETA_OK ? 0 : -1;
  }
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_ITEMS) {
    /* Object repr policy is tracked by issue #26; never silently emit nothing. */
    jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
    return -1;
  }
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_RANGE) {
    JINJA_CMETA_VALUE value = {.kind = JINJA_CMETA_VALUE_RANGE, .range = node->range};
    JINJA_CMETA_STATUS status = jinja_dump_value_repr(provider, &value, 0u, out_fn, renderer_data);
    if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
    return status == JINJA_CMETA_OK ? 0 : -1;
  }
  if (jinja_expression_is_container(node->expression_kind)) {
    JINJA_CMETA_VALUE value = {
        .identity = node->value_identity,
        .kind = node->expression_kind == JINJA_CMETA_EXPRESSION_LIST    ? JINJA_CMETA_VALUE_LIST
                : node->expression_kind == JINJA_CMETA_EXPRESSION_TUPLE ? JINJA_CMETA_VALUE_TUPLE
                                                                        : JINJA_CMETA_VALUE_DICT,
        .collection_values = node->collection_values,
        .collection_item_count = node->collection_item_count};
    JINJA_CMETA_STATUS status = jinja_dump_value_repr(provider, &value, 0u, out_fn, renderer_data);
    if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
    return status == JINJA_CMETA_OK ? 0 : -1;
  }
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_BOOL && node->desc->kind == CMETA_DATA_BOOL) {
    bool value;
    memcpy(&value, node->object, sizeof(value));
    return out_fn(value ? "True" : "False", value ? 4u : 5u, renderer_data);
  }
  switch (node->desc->kind) {
  case CMETA_DATA_BOOL: {
    bool value;
    memcpy(&value, node->object, sizeof(value));
    return out_fn(value ? "true" : "false", value ? 4u : 5u, renderer_data);
  }
  case CMETA_DATA_SINT: {
    int64_t value;
    JINJA_CMETA_STATUS status = jinja_read_signed(jinja_node_view(node), &value);
    if (status != JINJA_CMETA_OK) {
      jinja_provider_fail(provider, status);
      return -1;
    }
    written = snprintf(buffer, sizeof(buffer), "%lld", (long long)value);
    break;
  }
  case CMETA_DATA_UINT: {
    uint64_t value;
    JINJA_CMETA_STATUS status = jinja_read_unsigned(jinja_node_view(node), &value);
    if (status != JINJA_CMETA_OK) {
      jinja_provider_fail(provider, status);
      return -1;
    }
    written = snprintf(buffer, sizeof(buffer), "%llu", (unsigned long long)value);
    break;
  }
  case CMETA_DATA_FLOAT: {
    double value;
    size_t size;
    JINJA_CMETA_STATUS status = jinja_read_float(jinja_node_view(node), &value);
    if (status != JINJA_CMETA_OK) {
      jinja_provider_fail(provider, status);
      return -1;
    }
    if (!jinja_float_format(value, buffer, sizeof(buffer), &size)) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
      return -1;
    }
    written = (int)size;
    break;
  }
  case CMETA_DATA_STRING:
  case CMETA_DATA_BYTES: {
    const unsigned char *data = NULL;
    size_t size = 0u;
    cmeta_status status =
        cmeta_data_buffer_read(node->desc, node->object, provider->shared.semantics.max_string_bytes, &data, &size);
    if (status != CMETA_OK) {
      jinja_provider_fail(provider, status == CMETA_CAPACITY_EXCEEDED ? JINJA_CMETA_ERR_CAPACITY
                                                                      : JINJA_CMETA_ERR_METADATA);
      return -1;
    }
    if (size == 0u) return 0;
    if (out_fn((const char *)data, size, renderer_data) != 0) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
      return -1;
    }
    return 0;
  }
  case CMETA_DATA_ENUM: {
    const cmeta_data_enum_shape *shape = (const cmeta_data_enum_shape *)node->desc->shape;
    int64_t value;
    const char *text;
    if (cmeta_data_enum_read(node->desc, node->object, &value) != CMETA_OK || shape == NULL ||
        (text = cmeta_enum_to_string(shape->meta, value)) == NULL) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
      return -1;
    }
    return out_fn(text, strlen(text), renderer_data);
  }
  case CMETA_DATA_STRUCT:
  case CMETA_DATA_CUSTOM:
    return 0;
  default:
    jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
    return -1;
  }

  if (written < 0 || (size_t)written >= sizeof(buffer)) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
    return -1;
  }
  if (out_fn(buffer, (size_t)written, renderer_data) != 0) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
    return -1;
  }
  return 0;
}

int jinja_output_verbatim(const char *text, size_t size, void *opaque) {
  JINJA_CMETA_PROVIDER *provider = (JINJA_CMETA_PROVIDER *)opaque;
  if (jinja_output_suppressed(provider)) return 0;
  if (provider->shared.status != JINJA_CMETA_OK) return -1;
  if (provider->capture_depth != 0u) {
    size_t slot = provider->capture_stack[provider->capture_depth - 1u];
    JINJA_CMETA_STATUS append_status;
    if (provider->shared.output.capture_bytes > provider->shared.semantics.max_string_bytes ||
        size > provider->shared.semantics.max_string_bytes - provider->shared.output.capture_bytes ||
        !jinja_cmeta_string_append_fits(jinja_cmeta_text_length(&provider->shared.output.capture_buffers[slot]), size, SIZE_MAX)) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_CAPACITY);
      return -1;
    }
    append_status = jinja_cmeta_text_append(&provider->shared.output.capture_buffers[slot], text, size);
    if (append_status != JINJA_CMETA_OK) {
      jinja_provider_fail(provider, append_status);
      return -1;
    }
    provider->shared.output.capture_bytes += size;
    return 0;
  }
  return provider->shared.output.renderer->write(text, size, provider->shared.output.renderer_data);
}

int jinja_output_escaped(const char *text, size_t size, void *opaque) {
  return jinja_html_write(text, size, jinja_output_verbatim, opaque);
}

JINJA_CMETA_STATUS jinja_string_value(JINJA_CMETA_PROVIDER *provider,
                                            JINJA_CMETA_VALUE *operand,
                                            JINJA_CMETA_VALUE *value) {
  if (provider->shared.semantics.strict_undefined && operand != NULL &&
      operand->kind == JINJA_CMETA_VALUE_UNDEFINED)
    return JINJA_CMETA_ERR_RENDER;
  if (jinja_value_is_string(operand)) {
    JINJA_CMETA_SCALAR scalar;
    JINJA_CMETA_STATUS status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, operand, &scalar);
    if (status == JINJA_CMETA_OK)
      *value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
          .identity = operand->identity,
          .string_safe = jinja_value_is_safe(operand),
          .string = vstr_from_buf((const char *)scalar.data, scalar.size)};
    return status;
  }
  JINJA_CMETA_VALUE empty = {.kind = JINJA_CMETA_VALUE_STRING, .string = vstr_from_cstr("")};
  return jinja_concat_values(provider, operand, &empty, value);
}

JINJA_CMETA_STATUS jinja_safety_value(JINJA_CMETA_PROVIDER *provider,
                                             JINJA_CMETA_VALUE *operand,
                                             JINJA_CMETA_EXPRESSION_KIND kind,
                                             JINJA_CMETA_VALUE *value) {
  JINJA_CMETA_STATUS status = jinja_string_value(provider, operand, value);
  size_t start = provider->shared.output.slice_byte_count;
  if (status != JINJA_CMETA_OK) return status;
  if (kind != JINJA_CMETA_EXPRESSION_ESCAPE || !value->string_safe)
    value->identity = (JINJA_CMETA_IDENTITY){0};
  if (kind != JINJA_CMETA_EXPRESSION_SAFE &&
      (kind == JINJA_CMETA_EXPRESSION_FORCEESCAPE || !value->string_safe) && value->string.len != 0u) {
    if (jinja_html_write(value->string.data, value->string.len, jinja_concat_write, provider) != 0)
      return provider->shared.status;
    value->string = vstr_from_buf(provider->shared.output.slice_bytes + start, provider->shared.output.slice_byte_count - start);
  }
  value->string_safe = 1;
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_markup_concat(JINJA_CMETA_PROVIDER *provider,
                                               JINJA_CMETA_VALUE *left,
                                               JINJA_CMETA_VALUE *right,
                                               JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_VALUE escaped_left, escaped_right;
  JINJA_CMETA_STATUS status;
  if (!jinja_value_is_safe(left) && !jinja_value_is_safe(right))
    return jinja_concat_values(provider, left, right, result);
  status = jinja_safety_value(provider, left, JINJA_CMETA_EXPRESSION_ESCAPE, &escaped_left);
  if (status == JINJA_CMETA_OK)
    status = jinja_safety_value(provider, right, JINJA_CMETA_EXPRESSION_ESCAPE, &escaped_right);
  if (status == JINJA_CMETA_OK)
    status = jinja_concat_values(provider, &escaped_left, &escaped_right, result);
  if (status == JINJA_CMETA_OK) result->string_safe = 1;
  return status;
}

JINJA_CMETA_STATUS jinja_pprint_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, JINJA_CMETA_VALUE *result) {
  const size_t start = provider->shared.output.slice_byte_count;
  JINJA_CMETA_STATUS status = jinja_dump_value_repr(provider, operand, 0u,
      jinja_concat_write, provider);
  if (status != JINJA_CMETA_OK) return status;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
      .string = vstr_from_buf(provider->shared.output.slice_bytes + start,
          provider->shared.output.slice_byte_count - start)};
  return JINJA_CMETA_OK;
}

typedef struct JINJA_CMETA_JSON_ENTRY {
  JINJA_CMETA_VALUE key;
  JINJA_CMETA_VALUE value;
} JINJA_CMETA_JSON_ENTRY;

static JINJA_CMETA_STATUS jinja_json_write(JINJA_CMETA_PROVIDER *provider,
                                           const char *text, size_t size) {
  if (jinja_concat_write(text, size, provider) != 0) return provider->shared.status;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_json_escape_u16(JINJA_CMETA_PROVIDER *provider, uint16_t value) {
  static const char hex[] = "0123456789abcdef";
  const char escaped[] = {'\\', 'u', hex[(value >> 12u) & 0x0fu], hex[(value >> 8u) & 0x0fu],
                          hex[(value >> 4u) & 0x0fu], hex[value & 0x0fu]};
  return jinja_json_write(provider, escaped, sizeof(escaped));
}

static JINJA_CMETA_STATUS jinja_json_string(JINJA_CMETA_PROVIDER *provider, vstr string) {
  size_t cursor = 0u;
  JINJA_CMETA_STATUS status;

  if (!vstr_is_valid(string) || vstr_utf8_invalid_offset(string) != SIZE_MAX)
    return JINJA_CMETA_ERR_METADATA;
  status = jinja_json_write(provider, "\"", 1u);
  while (status == JINJA_CMETA_OK && cursor < string.len) {
    unicode_scalar scalar;
    const size_t before = cursor;
    if (unicode_utf8_next(string, &cursor, &scalar) != SALTS_UNICODE_OK)
      return JINJA_CMETA_ERR_METADATA;
    switch (scalar.value) {
    case '\b': status = jinja_json_write(provider, "\\b", 2u); break;
    case '\t': status = jinja_json_write(provider, "\\t", 2u); break;
    case '\n': status = jinja_json_write(provider, "\\n", 2u); break;
    case '\f': status = jinja_json_write(provider, "\\f", 2u); break;
    case '\r': status = jinja_json_write(provider, "\\r", 2u); break;
    case '"': status = jinja_json_write(provider, "\\\"", 2u); break;
    case '\\': status = jinja_json_write(provider, "\\\\", 2u); break;
    case '\'': status = jinja_json_write(provider, "\\u0027", 6u); break;
    case '&': status = jinja_json_write(provider, "\\u0026", 6u); break;
    case '<': status = jinja_json_write(provider, "\\u003c", 6u); break;
    case '>': status = jinja_json_write(provider, "\\u003e", 6u); break;
    default:
      if (scalar.value < 0x20u) status = jinja_json_escape_u16(provider, (uint16_t)scalar.value);
      else if (scalar.value <= 0x7fu)
        status = jinja_json_write(provider, string.data + before, cursor - before);
      else if (scalar.value <= 0xffffu)
        status = jinja_json_escape_u16(provider, (uint16_t)scalar.value);
      else {
        const uint32_t pair = scalar.value - 0x10000u;
        status = jinja_json_escape_u16(provider, (uint16_t)(0xd800u + (pair >> 10u)));
        if (status == JINJA_CMETA_OK)
          status = jinja_json_escape_u16(provider, (uint16_t)(0xdc00u + (pair & 0x3ffu)));
      }
      break;
    }
  }
  if (status == JINJA_CMETA_OK) status = jinja_json_write(provider, "\"", 1u);
  return status;
}

static JINJA_CMETA_STATUS jinja_json_float_text(double value, char output[64], size_t *size) {
  int written;
  size_t length;

  if (!isfinite(value) || output == NULL || size == NULL) return JINJA_CMETA_ERR_RENDER;
  written = snprintf(output, 64u, "%.17g", value);
  if (written < 0 || written >= 64) return JINJA_CMETA_ERR_RENDER;
  length = (size_t)written;
  if (strchr(output, '.') == NULL && strchr(output, 'e') == NULL && strchr(output, 'E') == NULL) {
    if (length + 2u >= 64u) return JINJA_CMETA_ERR_RENDER;
    output[length++] = '.';
    output[length++] = '0';
    output[length] = '\0';
  }
  *size = length;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_json_scalar(JINJA_CMETA_PROVIDER *provider,
                                            const JINJA_CMETA_VALUE *value) {
  JINJA_CMETA_SCALAR scalar;
  JINJA_CMETA_STATUS status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, value, &scalar);
  char number[64];
  size_t size = 0u;

  if (status != JINJA_CMETA_OK) return status;
  switch (scalar.kind) {
  case JINJA_CMETA_SCALAR_NONE: return jinja_json_write(provider, "null", 4u);
  case JINJA_CMETA_SCALAR_BOOL:
    return jinja_json_write(provider, scalar.boolean ? "true" : "false", scalar.boolean ? 4u : 5u);
  case JINJA_CMETA_SCALAR_SINT:
    size = (size_t)snprintf(number, sizeof(number), "%lld", (long long)scalar.sint);
    break;
  case JINJA_CMETA_SCALAR_UINT:
    size = (size_t)snprintf(number, sizeof(number), "%llu", (unsigned long long)scalar.uint);
    break;
  case JINJA_CMETA_SCALAR_FLOAT:
    status = jinja_json_float_text(scalar.floating, number, &size);
    if (status != JINJA_CMETA_OK) return status;
    break;
  case JINJA_CMETA_SCALAR_STRING:
    return jinja_json_string(provider, vstr_from_buf((const char *)scalar.data, scalar.size));
  case JINJA_CMETA_SCALAR_UNDEFINED:
    return JINJA_CMETA_ERR_RENDER;
  }
  if (size >= sizeof(number)) return JINJA_CMETA_ERR_RENDER;
  return jinja_json_write(provider, number, size);
}

static JINJA_CMETA_STATUS jinja_json_key(JINJA_CMETA_PROVIDER *provider,
                                         const JINJA_CMETA_VALUE *key) {
  JINJA_CMETA_SCALAR scalar;
  JINJA_CMETA_STATUS status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, key, &scalar);
  char number[64];
  size_t size = 0u;

  if (status != JINJA_CMETA_OK) return status;
  switch (scalar.kind) {
  case JINJA_CMETA_SCALAR_STRING:
    return jinja_json_string(provider, vstr_from_buf((const char *)scalar.data, scalar.size));
  case JINJA_CMETA_SCALAR_NONE: return jinja_json_string(provider, vstr_from_cstr("null"));
  case JINJA_CMETA_SCALAR_BOOL:
    return jinja_json_string(provider, vstr_from_cstr(scalar.boolean ? "true" : "false"));
  case JINJA_CMETA_SCALAR_SINT:
    size = (size_t)snprintf(number, sizeof(number), "%lld", (long long)scalar.sint);
    break;
  case JINJA_CMETA_SCALAR_UINT:
    size = (size_t)snprintf(number, sizeof(number), "%llu", (unsigned long long)scalar.uint);
    break;
  case JINJA_CMETA_SCALAR_FLOAT:
    status = jinja_json_float_text(scalar.floating, number, &size);
    if (status != JINJA_CMETA_OK) return status;
    break;
  case JINJA_CMETA_SCALAR_UNDEFINED:
    return JINJA_CMETA_ERR_RENDER;
  }
  if (size >= sizeof(number)) return JINJA_CMETA_ERR_RENDER;
  return jinja_json_string(provider, vstr_from_buf(number, size));
}

static JINJA_CMETA_STATUS jinja_json_indent(JINJA_CMETA_PROVIDER *provider, size_t width,
                                            size_t depth) {
  static const char spaces[] = "                                ";
  size_t count;
  JINJA_CMETA_STATUS status = jinja_json_write(provider, "\n", 1u);
  if (status != JINJA_CMETA_OK) return status;
  if (width != 0u && depth > provider->shared.semantics.max_string_bytes / width)
    return JINJA_CMETA_ERR_CAPACITY;
  count = width * depth;
  while (count != 0u) {
    const size_t chunk = count < sizeof(spaces) - 1u ? count : sizeof(spaces) - 1u;
    status = jinja_json_write(provider, spaces, chunk);
    if (status != JINJA_CMETA_OK) return status;
    count -= chunk;
  }
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_json_value(JINJA_CMETA_PROVIDER *provider,
                                           const JINJA_CMETA_VALUE *value, size_t depth,
                                           int pretty, size_t indent);

static JINJA_CMETA_STATUS jinja_json_array(JINJA_CMETA_PROVIDER *provider,
                                           const JINJA_CMETA_VALUE *values, size_t count,
                                           size_t depth, int pretty, size_t indent) {
  JINJA_CMETA_STATUS status;
  if (count != 0u && values == NULL) return JINJA_CMETA_ERR_RENDER;
  status = jinja_json_write(provider, "[", 1u);
  for (size_t i = 0u; status == JINJA_CMETA_OK && i < count; ++i) {
    if (pretty) status = jinja_json_indent(provider, indent, depth + 1u);
    if (status == JINJA_CMETA_OK)
      status = jinja_json_value(provider, &values[i], depth + 1u, pretty, indent);
    if (status == JINJA_CMETA_OK && i + 1u < count)
      status = jinja_json_write(provider, pretty ? "," : ", ", pretty ? 1u : 2u);
  }
  if (status == JINJA_CMETA_OK && pretty && count != 0u)
    status = jinja_json_indent(provider, indent, depth);
  if (status == JINJA_CMETA_OK) status = jinja_json_write(provider, "]", 1u);
  return status;
}

static JINJA_CMETA_STATUS jinja_json_range(JINJA_CMETA_PROVIDER *provider,
                                           const JINJA_CMETA_RANGE *range, size_t depth,
                                           int pretty, size_t indent) {
  JINJA_CMETA_STATUS status;
  if (range == NULL) return JINJA_CMETA_ERR_RENDER;
  status = jinja_json_write(provider, "[", 1u);
  for (uint64_t i = 0u; status == JINJA_CMETA_OK && i < range->count; ++i) {
    JINJA_CMETA_VALUE item = {.kind = JINJA_CMETA_VALUE_INTEGER,
                              .integer = jinja_range_item(range, i)};
    if (pretty) status = jinja_json_indent(provider, indent, depth + 1u);
    if (status == JINJA_CMETA_OK)
      status = jinja_json_value(provider, &item, depth + 1u, pretty, indent);
    if (status == JINJA_CMETA_OK && i + 1u < range->count)
      status = jinja_json_write(provider, pretty ? "," : ", ", pretty ? 1u : 2u);
  }
  if (status == JINJA_CMETA_OK && pretty && range->count != 0u)
    status = jinja_json_indent(provider, indent, depth);
  if (status == JINJA_CMETA_OK) status = jinja_json_write(provider, "]", 1u);
  return status;
}

static JINJA_CMETA_STATUS jinja_json_key_order(JINJA_CMETA_PROVIDER *provider,
                                               const JINJA_CMETA_VALUE *left,
                                               const JINJA_CMETA_VALUE *right, int *after) {
  JINJA_CMETA_SCALAR a = {0}, b = {0};
  JINJA_CMETA_STATUS status;
  size_t common;
  int compare;

  if (after == NULL) return JINJA_CMETA_ERR_RENDER;
  *after = 0;
  status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, left, &a);
  if (status == JINJA_CMETA_OK) status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, right, &b);
  if (status != JINJA_CMETA_OK) return status;
  if (a.kind != JINJA_CMETA_SCALAR_STRING || b.kind != JINJA_CMETA_SCALAR_STRING) return JINJA_CMETA_OK;
  if (vstr_utf8_invalid_offset(vstr_from_buf((const char *)a.data, a.size)) != SIZE_MAX ||
      vstr_utf8_invalid_offset(vstr_from_buf((const char *)b.data, b.size)) != SIZE_MAX)
    return JINJA_CMETA_ERR_METADATA;
  common = a.size < b.size ? a.size : b.size;
  compare = common == 0u ? 0 : memcmp(a.data, b.data, common);
  *after = compare > 0 || (compare == 0 && a.size > b.size);
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_json_dict(JINJA_CMETA_PROVIDER *provider,
                                          const JINJA_CMETA_VALUE *dict, size_t depth,
                                          int pretty, size_t indent) {
  JINJA_CMETA_JSON_ENTRY *entries;
  size_t count, used = 0u;
  JINJA_CMETA_STATUS status;

  if (dict == NULL || dict->kind != JINJA_CMETA_VALUE_DICT) return JINJA_CMETA_ERR_RENDER;
  status = jinja_dict_unique_count(&provider->shared.semantics, dict, depth, &count);
  if (status != JINJA_CMETA_OK) return status;
  entries = count == 0u ? NULL : (JINJA_CMETA_JSON_ENTRY *)jinja_provider_zero(provider, count,
      sizeof(*entries));
  if (count != 0u && entries == NULL) return provider->shared.status;
  for (size_t i = 0u; status == JINJA_CMETA_OK && i < dict->collection_item_count; ++i) {
    JINJA_CMETA_VALUE ignored;
    int first;
    status = jinja_dict_entry_is_first(&provider->shared.semantics, dict, i, depth, &first);
    if (status == JINJA_CMETA_OK && first) {
      int found = 0;
      status = jinja_dict_entry_value(&provider->shared.semantics, dict, i, depth, &entries[used].key, &ignored);
      if (status == JINJA_CMETA_OK)
        status = jinja_dict_lookup(&provider->shared.semantics, dict, &entries[used].key, depth, &entries[used].value, &found);
      if (status == JINJA_CMETA_OK && !found) status = JINJA_CMETA_ERR_RENDER;
      if (status == JINJA_CMETA_OK) ++used;
    }
  }
  if (status != JINJA_CMETA_OK) goto cleanup;
  if (used != count) {
    status = JINJA_CMETA_ERR_RENDER;
    goto cleanup;
  }
  for (size_t i = 1u; i < count; ++i) {
    size_t cursor = i;
    while (cursor != 0u) {
      int after;
      status = jinja_json_key_order(provider, &entries[cursor - 1u].key, &entries[cursor].key, &after);
      if (status != JINJA_CMETA_OK || !after) break;
      JINJA_CMETA_JSON_ENTRY swap = entries[cursor];
      entries[cursor] = entries[cursor - 1u];
      entries[cursor - 1u] = swap;
      --cursor;
    }
    if (status != JINJA_CMETA_OK) goto cleanup;
  }
  status = jinja_json_write(provider, "{", 1u);
  for (size_t i = 0u; status == JINJA_CMETA_OK && i < count; ++i) {
    if (pretty) status = jinja_json_indent(provider, indent, depth + 1u);
    if (status == JINJA_CMETA_OK) status = jinja_json_key(provider, &entries[i].key);
    if (status == JINJA_CMETA_OK) status = jinja_json_write(provider, ": ", 2u);
    if (status == JINJA_CMETA_OK)
      status = jinja_json_value(provider, &entries[i].value, depth + 1u, pretty, indent);
    if (status == JINJA_CMETA_OK && i + 1u < count)
      status = jinja_json_write(provider, pretty ? "," : ", ", pretty ? 1u : 2u);
  }
  if (status == JINJA_CMETA_OK && pretty && count != 0u)
    status = jinja_json_indent(provider, indent, depth);
  if (status == JINJA_CMETA_OK) status = jinja_json_write(provider, "}", 1u);
cleanup:
  jinja_cmeta_memory_drop(entries);
  return status;
}

static JINJA_CMETA_STATUS jinja_json_struct(JINJA_CMETA_PROVIDER *provider,
                                            JINJA_CMETA_BORROWED_VIEW node, size_t depth,
                                            int pretty, size_t indent) {
  cmeta_object_ref object = CMETA_OBJECT_REF_INIT;
  cmeta_cleanup cleanup = CMETA_CLEANUP_INIT;
  const cmeta_data_struct_shape *shape;
  JINJA_CMETA_STATUS status;
  cmeta_status object_status;

  if (node.object == NULL || !cmeta_data_desc_valid(node.desc) ||
      node.desc->kind != CMETA_DATA_STRUCT)
    return JINJA_CMETA_ERR_METADATA;
  shape = (const cmeta_data_struct_shape *)node.desc->shape;
  object_status = cmeta_object_borrow(&object, (void *)node.object, node.desc, NULL);
  if (object_status != CMETA_OK) return JINJA_CMETA_ERR_METADATA;
  object_status = cmeta_cleanup_object(&cleanup, &object);
  if (object_status != CMETA_OK) {
    cmeta_object_release(&object);
    return JINJA_CMETA_ERR_METADATA;
  }
  status = jinja_json_write(provider, "{", 1u);
  for (size_t i = 0u; status == JINJA_CMETA_OK && i < shape->field_count; ++i) {
    const cmeta_data_field_desc *field = cmeta_data_struct_field(shape, i);
    const cmeta_data_desc *child_desc = NULL;
    const void *child = NULL;
    int found = 0;
    JINJA_CMETA_VALUE child_value;
    if (field == NULL || field->name == NULL) {
      status = JINJA_CMETA_ERR_METADATA;
      break;
    }
    status = jinja_object_field_read(&provider->shared.field_name, provider->shared.memory, &object, vstr_from_cstr(field->name),
        &child_desc, &child, &found);
    if (status != JINJA_CMETA_OK) break;
    if (!found) {
      status = JINJA_CMETA_ERR_METADATA;
      break;
    }
    if (pretty) status = jinja_json_indent(provider, indent, depth + 1u);
    if (status == JINJA_CMETA_OK) status = jinja_json_string(provider, vstr_from_cstr(field->name));
    if (status == JINJA_CMETA_OK) status = jinja_json_write(provider, ": ", 2u);
    child_value = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_BORROWED,
        .borrowed = {.object = child, .desc = child_desc}};
    if (status == JINJA_CMETA_OK)
      status = jinja_json_value(provider, &child_value, depth + 1u, pretty, indent);
    if (status == JINJA_CMETA_OK && i + 1u < shape->field_count)
      status = jinja_json_write(provider, pretty ? "," : ", ", pretty ? 1u : 2u);
  }
  if (status == JINJA_CMETA_OK && pretty && shape->field_count != 0u)
    status = jinja_json_indent(provider, indent, depth);
  if (status == JINJA_CMETA_OK) status = jinja_json_write(provider, "}", 1u);
  cmeta_cleanup_run(&cleanup);
  return status;
}

static JINJA_CMETA_STATUS jinja_json_value_impl(JINJA_CMETA_PROVIDER *provider,
                                                const JINJA_CMETA_VALUE *value, size_t depth,
                                                int pretty, size_t indent) {
  if (value->kind == JINJA_CMETA_VALUE_LIST || value->kind == JINJA_CMETA_VALUE_TUPLE)
    return jinja_json_array(provider, value->collection_values, value->collection_item_count,
                            depth, pretty, indent);
  if (value->kind == JINJA_CMETA_VALUE_RANGE)
    return jinja_json_range(provider, &value->range, depth, pretty, indent);
  if (value->kind == JINJA_CMETA_VALUE_DICT)
    return jinja_json_dict(provider, value, depth, pretty, indent);
  if (value->kind == JINJA_CMETA_VALUE_BORROWED) {
    const cmeta_data_desc *desc = value->borrowed.desc;
    if (value->borrowed.object == NULL || !cmeta_data_desc_valid(desc)) return JINJA_CMETA_ERR_METADATA;
    if (desc->kind == CMETA_DATA_STRUCT)
      return jinja_json_struct(provider, value->borrowed, depth, pretty, indent);
    if (desc->kind == CMETA_DATA_SEQUENCE || desc->kind == CMETA_DATA_SET) {
      JINJA_CMETA_VALUE source = *value;
      JINJA_CMETA_VALUE list;
      JINJA_CMETA_STATUS status = jinja_materialize_list(provider, &source, &list);
      if (status != JINJA_CMETA_OK) return status;
      return jinja_json_array(provider, list.collection_values, list.collection_item_count,
                              depth, pretty, indent);
    }
  }
  return jinja_json_scalar(provider, value);
}

static JINJA_CMETA_STATUS jinja_json_value(JINJA_CMETA_PROVIDER *provider,
                                           const JINJA_CMETA_VALUE *value, size_t depth,
                                           int pretty, size_t indent) {
  JINJA_CMETA_STATUS status = jinja_value_traversal_enter(&provider->shared.semantics);
  if (status != JINJA_CMETA_OK) return status;
  status = jinja_json_value_impl(provider, value, depth, pretty, indent);
  --provider->shared.semantics.value_depth;
  return status;
}

JINJA_CMETA_STATUS jinja_tojson_value(JINJA_CMETA_PROVIDER *provider,
                                             JINJA_CMETA_VALUE *operand,
                                             const JINJA_CMETA_VALUE *indent_value,
                                             JINJA_CMETA_VALUE *result) {
  const size_t start = provider->shared.output.slice_byte_count;
  size_t indent = 0u;
  int pretty = 0;
  JINJA_CMETA_STATUS status;

  if (indent_value != NULL && indent_value->kind != JINJA_CMETA_VALUE_NONE) {
    int valid;
    int64_t requested;
    status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, indent_value, &requested, &valid);
    if (status != JINJA_CMETA_OK) return status;
    if (!valid || requested < 0) return JINJA_CMETA_ERR_RENDER;
    indent = (size_t)requested;
    pretty = 1;
  }
  status = jinja_json_value(provider, operand, 0u, pretty, indent);
  if (status != JINJA_CMETA_OK) return status;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING, .string_safe = 1,
      .string = vstr_from_buf(provider->shared.output.slice_bytes + start,
          provider->shared.output.slice_byte_count - start)};
  return JINJA_CMETA_OK;
}

int jinja_concat_write(const char *text, size_t size, void *opaque) {
  JINJA_CMETA_PROVIDER *provider = (JINJA_CMETA_PROVIDER *)opaque;
  if (!jinja_string_bytes_fit(provider, size)) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_CAPACITY);
    return -1;
  }
  if (size == 0u) return 0;
  if (provider->shared.output.slice_bytes == NULL) {
    provider->shared.output.slice_bytes = (char *)jinja_provider_allocate(provider, provider->shared.semantics.max_string_bytes, sizeof(char));
    if (provider->shared.output.slice_bytes == NULL) {
      jinja_provider_fail(provider, provider->shared.status);
      return -1;
    }
  }
  memcpy(provider->shared.output.slice_bytes + provider->shared.output.slice_byte_count, text, size);
  provider->shared.output.slice_byte_count += size;
  return 0;
}

int jinja_string_write(const char *text, size_t size, void *opaque) {
  JINJA_CMETA_STRING_OUTPUT *output = (JINJA_CMETA_STRING_OUTPUT *)opaque;
  JINJA_CMETA_PROVIDER *provider = output->provider;
  if (!jinja_string_bytes_fit(provider, size) ||
      !jinja_cmeta_string_append_fits(jinja_cmeta_text_length(&output->bytes), size, SIZE_MAX)) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_CAPACITY);
    return -1;
  }
  if (size == 0u) return 0;
  JINJA_CMETA_STATUS status = JINJA_CMETA_OK;
  if (output->bytes.bytes == NULL)
    status = jinja_cmeta_text_init(&output->bytes, provider->shared.memory);
  if (status == JINJA_CMETA_OK)
    status = jinja_cmeta_text_append(&output->bytes, text, size);
  if (status != JINJA_CMETA_OK) {
    jinja_provider_fail(provider, status);
    return -1;
  }
  provider->shared.output.pending_string_bytes += size;
  return 0;
}

static JINJA_CMETA_STATUS jinja_concat_operand(JINJA_CMETA_STRING_OUTPUT *output,
                                               JINJA_CMETA_VALUE *value) {
  JINJA_CMETA_PROVIDER *provider = output->provider;
  if (value->kind == JINJA_CMETA_VALUE_UNDEFINED) return JINJA_CMETA_OK;
  if (value->kind == JINJA_CMETA_VALUE_MODULE) {
    if (value->instance == NULL || value->instance->module_state != JINJA_CMETA_MODULE_READY)
      return JINJA_CMETA_ERR_METADATA;
    const vstr body = value->instance->module_body;
    return jinja_string_write(body.data, body.len, output) == 0
        ? JINJA_CMETA_OK : provider->shared.status;
  }
  if (value->kind == JINJA_CMETA_VALUE_STRING ||
      (value->kind == JINJA_CMETA_VALUE_BORROWED && value->borrowed.desc != NULL &&
       value->borrowed.desc->kind == CMETA_DATA_STRING)) {
    JINJA_CMETA_SCALAR scalar;
    JINJA_CMETA_STATUS status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, value, &scalar);
    if (status != JINJA_CMETA_OK) return status;
    return jinja_string_write((const char *)scalar.data, scalar.size, output) == 0
               ? JINJA_CMETA_OK
               : provider->shared.status;
  }
  return jinja_dump_value_repr(provider, value, 0u, jinja_string_write, output);
}

JINJA_CMETA_STATUS jinja_string_finish(JINJA_CMETA_STRING_OUTPUT *output,
    JINJA_CMETA_STATUS status, JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_PROVIDER *provider = output->provider;
  if (provider->shared.status != JINJA_CMETA_OK) status = provider->shared.status;
  const size_t size = jinja_cmeta_text_length(&output->bytes);
  provider->shared.output.pending_string_bytes -= size;
  if (status == JINJA_CMETA_OK) {
    const size_t offset = provider->shared.output.slice_byte_count;
    if (jinja_concat_write(jinja_cmeta_text_data(&output->bytes), size, provider) != 0) status = provider->shared.status;
    else *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
        .string = size == 0u ? vstr_from_cstr("") : vstr_from_buf(provider->shared.output.slice_bytes + offset, size)};
  }
  jinja_cmeta_text_destroy(&output->bytes);
  return status;
}

JINJA_CMETA_STATUS jinja_concat_values(JINJA_CMETA_PROVIDER *provider,
                                              JINJA_CMETA_VALUE *left, JINJA_CMETA_VALUE *right,
                                              JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_STRING_OUTPUT output = {.provider = provider};
  JINJA_CMETA_STATUS status = jinja_concat_operand(&output, left);
  if (status == JINJA_CMETA_OK) status = jinja_concat_operand(&output, right);
  return jinja_string_finish(&output, status, result);
}

int jinja_html_write(const char *text, size_t size,
                            int (*write)(const char *, size_t, void *), void *opaque) {
  size_t start = 0u, i;
  for (i = 0u; i < size; ++i) {
    const char *entity;
    switch (text[i]) {
    case '&': entity = "&amp;"; break;
    case '<': entity = "&lt;"; break;
    case '>': entity = "&gt;"; break;
    case '\"': entity = "&#34;"; break;
    case '\'': entity = "&#39;"; break;
    default: continue;
    }
    if (i > start && write(text + start, i - start, opaque) != 0) return -1;
    if (write(entity, strlen(entity), opaque) != 0) return -1;
    start = i + 1u;
  }
  return start < size ? write(text + start, size - start, opaque) : 0;
}

JINJA_CMETA_RENDER_OPTIONS jinja_render_options(const JINJA_CMETA_RENDER_OPTIONS *options) {
  JINJA_CMETA_RENDER_OPTIONS result = JINJA_CMETA_RENDER_OPTIONS_INIT;
  if (options != NULL) result = *options;
  if (result.max_nodes == 0u) result.max_nodes = JINJA_CMETA_DEFAULT_MAX_NODES;
  if (result.max_string_bytes == 0u) result.max_string_bytes = JINJA_CMETA_DEFAULT_MAX_STRING_BYTES;
  if (result.max_render_depth == 0u) result.max_render_depth = JINJA_CMETA_MAX_BLOCK_DEPTH;
  if (result.max_value_visits == 0u) result.max_value_visits = JINJA_CMETA_DEFAULT_MAX_VALUE_VISITS;
  if (result.max_value_depth == 0u) result.max_value_depth = JINJA_CMETA_MAX_VALUE_DEPTH;
  return result;
}

typedef struct JINJA_STRING_OUTPUT {
  JINJA_CMETA_TEXT bytes;
  size_t limit;
  JINJA_CMETA_STATUS status;
} JINJA_STRING_OUTPUT;

static int jinja_string_output_write(const char *text, size_t size, void *opaque) {
  JINJA_STRING_OUTPUT *output = (JINJA_STRING_OUTPUT *)opaque;
  const size_t used = jinja_cmeta_text_length(&output->bytes);
  if (output->status != JINJA_CMETA_OK) return -1;
  if (!jinja_cmeta_string_append_fits(used, size, output->limit)) {
    output->status = JINJA_CMETA_ERR_CAPACITY;
    return -1;
  }
  output->status = jinja_cmeta_text_append(&output->bytes, text, size);
  return output->status == JINJA_CMETA_OK ? 0 : -1;
}

JINJA_CMETA_STATUS jinja_cmeta_render_string(const JINJA_CMETA_TEMPLATE *templ,
    const cmeta_data_desc *root_desc, const void *root, const JINJA_CMETA_RENDER_OPTIONS *options,
    char **out_text, JINJA_CMETA_ERROR *error) {
  return jinja_cmeta_render_string_ex(templ, root_desc, root, options, NULL, out_text, error);
}

JINJA_CMETA_STATUS jinja_cmeta_render_string_ex(const JINJA_CMETA_TEMPLATE *templ,
    const cmeta_data_desc *root_desc, const void *root, const JINJA_CMETA_RENDER_OPTIONS *options,
    const JINJA_CMETA_RUNTIME_CONFIG *config, char **out_text, JINJA_CMETA_ERROR *error) {
  const JINJA_CMETA_RENDERER renderer = {jinja_string_output_write};
  JINJA_STRING_OUTPUT output = {0};
  JINJA_CMETA_MEMORY memory = {.limit = SIZE_MAX};
  JINJA_CMETA_STATUS status;

  jinja_cmeta_error_clear(error);
  if (templ != NULL) jinja_cmeta_error_name(error, templ->name);
  if (out_text == NULL) {
    jinja_cmeta_error_set(error, JINJA_CMETA_ERR_INVALID_ARGUMENT, 0u, "out_text must not be NULL");
    return JINJA_CMETA_ERR_INVALID_ARGUMENT;
  }
  *out_text = NULL;
  output.limit = jinja_render_options(options).max_string_bytes;
  status = jinja_cmeta_text_init(&output.bytes, &memory);
  if (status != JINJA_CMETA_OK) {
    jinja_cmeta_error_set(error, status, 0u, "unable to initialize the string renderer");
    return status;
  }
  status = jinja_cmeta_render_internal(templ, root_desc, root, options, &renderer, &output, config, &memory, error);
  if (output.status != JINJA_CMETA_OK) {
    status = output.status;
    jinja_cmeta_error_set(error, status, error == NULL ? 0u : error->offset,
        "unable to retain rendered output within byte budget");
  }
  if (status == JINJA_CMETA_OK) {
    const size_t bytes = jinja_cmeta_text_length(&output.bytes) + 1u;
    void *copy = NULL;
    status = jinja_cmeta_memory_status(jinja_cmeta_memory_allocate(&memory, bytes, &copy));
    if (status == JINJA_CMETA_OK) {
      memcpy(copy, jinja_cmeta_text_data(&output.bytes), bytes);
      /* The copy and retained output overlap in the ledger until transfer. */
      jinja_cmeta_memory_disown(&memory, bytes);
      *out_text = (char *)copy;
    } else {
      jinja_cmeta_error_set(error, status, 0u, "unable to copy the rendered output");
    }
  }
  jinja_cmeta_text_destroy(&output.bytes);
  return status;
}

void jinja_output_owner_destroy(JINJA_CMETA_OUTPUT_OWNER *output) {
  for (size_t i = 0u; i < output->capture_count; ++i)
    jinja_cmeta_text_destroy(&output->capture_buffers[i]);
  jinja_cmeta_memory_drop(output->capture_buffers);
  jinja_cmeta_memory_drop(output->slice_bytes);
}
