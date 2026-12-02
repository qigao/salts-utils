#include "jinja_cmeta_node.h"
#include "jinja_cmeta_borrow.h"
#include "jinja_cmeta_iterator.h"
#include "jinja_cmeta_scalar.h"
#include "jinja_cmeta_value_ops.h"

#include <cmeta/core_data.h>
#include <limits.h>
#include <string.h>

/* One cursor per loop; source storage and metadata are borrowed for the render.
 * Retaining the cursor preserves CSTL generation checks and linear traversal. */
typedef struct JINJA_CMETA_COLLECTION_CURSOR {
  cmeta_data_collection_borrow_cursor borrow;
  size_t count;
  size_t index;
} JINJA_CMETA_COLLECTION_CURSOR;

static int jinja_borrowed_truthy(JINJA_CMETA_PROVIDER *provider, JINJA_CMETA_BORROWED_VIEW node);

static const cmeta_type_identity jinja_cmeta_integer_identity =
    CMETA_TYPE_ID_ATOM_INIT("salts-utils.jinja-cmeta.IntegerLiteral.v1");
static const cmeta_type_desc jinja_cmeta_integer_type = {"int64_t",
                                                         sizeof(int64_t),
                                                         _Alignof(int64_t),
                                                         CMETA_T_INTEGER,
                                                         NULL,
                                                         NULL,
                                                         &jinja_cmeta_integer_identity};
static const cmeta_data_integer_shape jinja_cmeta_integer_shape = {
    (uint8_t)(sizeof(int64_t) * CHAR_BIT)};
static const cmeta_data_desc jinja_cmeta_integer_desc = {
    sizeof(cmeta_data_desc),
    CMETA_DATA_DESC_ABI_VERSION,
    "salts-utils.jinja-cmeta.IntegerLiteral.data.v1",
    "Jinja integer literal",
    CMETA_DATA_SINT,
    &jinja_cmeta_integer_type,
    &jinja_cmeta_integer_shape,
    NULL,
    NULL,
    NULL};

static const cmeta_data_buffer_shape jinja_cmeta_vstr_shape = {CMETA_DATA_BUFFER_BORROWED};
static const cmeta_data_desc jinja_cmeta_vstr_desc = {sizeof(cmeta_data_desc),
                                                      CMETA_DATA_DESC_ABI_VERSION,
                                                      "salts.vstr.data.v1",
                                                      "vstr",
                                                      CMETA_DATA_STRING,
                                                      &cmeta_vstr_cmeta_type,
                                                      &jinja_cmeta_vstr_shape,
                                                      &cmeta_vstr_cmeta_buffer_ops,
                                                      NULL,
                                                      NULL};


const cmeta_data_desc *jinja_cmeta_vstr_data(void) { return &jinja_cmeta_vstr_desc; }

static JINJA_CMETA_NODE *jinja_provider_reserve(JINJA_CMETA_PROVIDER *provider) {
  if (provider->shared.node_count == provider->shared.semantics.node_capacity) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_CAPACITY);
    return NULL;
  }
  return &provider->shared.nodes[provider->shared.node_count++];
}

JINJA_CMETA_NODE *jinja_provider_node(JINJA_CMETA_PROVIDER *provider, const void *object,
                                             const cmeta_data_desc *desc,
                                             JINJA_CMETA_NODE *parent) {
  JINJA_CMETA_NODE *node;
  if (object == NULL || !cmeta_data_desc_valid(desc)) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
    return NULL;
  }
  node = jinja_provider_reserve(provider);
  if (node == NULL) return NULL;
  node->object = object;
  node->desc = desc;
  node->parent = parent;
  node->expression_kind = 0;
  return node;
}

static JINJA_CMETA_NODE *jinja_provider_bool_node(JINJA_CMETA_PROVIDER *provider, bool value,
                                                  JINJA_CMETA_NODE *parent) {
  JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
  if (node == NULL) return NULL;
  node->owned_bool = value;
  node->object = &node->owned_bool;
  node->desc = &cmeta_data_bool;
  node->parent = parent;
  node->expression_kind = JINJA_CMETA_EXPRESSION_BOOL;
  return node;
}

static JINJA_CMETA_NODE *jinja_provider_integer_node(JINJA_CMETA_PROVIDER *provider, int64_t value,
                                                     JINJA_CMETA_NODE *parent) {
  JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
  if (node == NULL) return NULL;
  node->owned_integer = value;
  node->object = &node->owned_integer;
  node->desc = &jinja_cmeta_integer_desc;
  node->parent = parent;
  node->expression_kind = JINJA_CMETA_EXPRESSION_INTEGER;
  return node;
}

static JINJA_CMETA_NODE *jinja_provider_float_node(JINJA_CMETA_PROVIDER *provider, double value,
                                                   JINJA_CMETA_NODE *parent) {
  JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
  if (node == NULL) return NULL;
  node->owned_float = value;
  node->object = &node->owned_float;
  node->desc = &cmeta_data_double;
  node->parent = parent;
  node->expression_kind = JINJA_CMETA_EXPRESSION_FLOAT;
  return node;
}

static JINJA_CMETA_NODE *jinja_provider_string_node(JINJA_CMETA_PROVIDER *provider, vstr value,
                                                    JINJA_CMETA_NODE *parent) {
  JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
  if (node == NULL) return NULL;
  node->owned_string = value;
  node->object = &node->owned_string;
  node->desc = &jinja_cmeta_vstr_desc;
  node->parent = parent;
  node->expression_kind = JINJA_CMETA_EXPRESSION_STRING;
  return node;
}

static JINJA_CMETA_NODE *jinja_provider_collection_node(JINJA_CMETA_PROVIDER *provider,
                                                        const JINJA_CMETA_VALUE *value,
                                                        JINJA_CMETA_NODE *parent) {
  JINJA_CMETA_NODE *node;
  size_t visible_count;
  JINJA_CMETA_STATUS status;
  if (provider == NULL || value == NULL || !jinja_value_is_container(value->kind)) {
    if (provider != NULL) jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
    return NULL;
  }
  visible_count = value->collection_item_count;
  if (value->kind == JINJA_CMETA_VALUE_DICT) {
    status = jinja_dict_unique_count(&provider->shared.semantics, value, 0u, &visible_count);
    if (status != JINJA_CMETA_OK) {
      jinja_provider_fail(provider, status);
      return NULL;
    }
  }
  node = jinja_provider_reserve(provider);
  if (node == NULL) return NULL;
  node->owned_sequence = (cmeta_data_collection_view){NULL, visible_count, 0u, NULL};
  node->object = &node->owned_sequence;
  node->desc = &cmeta_data_sequence;
  node->parent = parent;
  node->collection_item_count = value->collection_item_count;
  node->collection_values = value->collection_values;
  node->expression_kind = value->kind == JINJA_CMETA_VALUE_LIST    ? JINJA_CMETA_EXPRESSION_LIST
                          : value->kind == JINJA_CMETA_VALUE_TUPLE ? JINJA_CMETA_EXPRESSION_TUPLE
                                                                   : JINJA_CMETA_EXPRESSION_DICT;
  return node;
}


static JINJA_CMETA_NODE *jinja_provider_iteration_child(JINJA_CMETA_NODE *child, size_t index,
                                                        size_t length, JINJA_CMETA_NODE *sequence) {
  if (child == NULL || sequence == NULL) return NULL;
  if (index >= length) return NULL;
  child->loop_index = index;
  child->loop_length = length;
  child->loop_sequence = sequence;
  child->loop_alias = sequence->loop_alias;
  child->has_loop_info = 1;
  return child;
}


JINJA_CMETA_NODE *jinja_nearest_loop_node(JINJA_CMETA_NODE *context) {
  JINJA_CMETA_NODE *candidate;
  for (candidate = context; candidate != NULL; candidate = candidate->parent)
    if (candidate->has_loop_info && !candidate->is_loop_object) return candidate;
  return NULL;
}

static JINJA_CMETA_NODE *jinja_find_loop_alias(JINJA_CMETA_NODE *context,
                                              const char *name, size_t size) {
  JINJA_CMETA_NODE *candidate;
  for (candidate = context; candidate != NULL; candidate = candidate->parent) {
    if (candidate->has_loop_info && !candidate->is_loop_object &&
        candidate->loop_alias.len == size && size != 0u &&
        memcmp(candidate->loop_alias.data, name, size) == 0)
      return candidate;
  }
  return NULL;
}

/* The physical cursor also counts missing values discarded by lookahead.
 * Retained nodes have stable addresses until the single render is destroyed. */
static JINJA_CMETA_NODE *jinja_loop_fetch(JINJA_CMETA_PROVIDER *provider,
                                        JINJA_CMETA_NODE *sequence) {
  if (sequence->loop_next_index > UINT_MAX || sequence->loop_next_index == SIZE_MAX) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_CAPACITY);
    return NULL;
  }
  JINJA_CMETA_NODE *child = jinja_iteration_child_at(sequence,
      (unsigned)sequence->loop_next_index, provider);
  if (child != NULL) ++sequence->loop_next_index;
  return child;
}

static JINJA_CMETA_NODE *jinja_loop_peek_node(JINJA_CMETA_PROVIDER *provider,
                                            JINJA_CMETA_NODE *sequence) {
  if (sequence->loop_peek == NULL) {
    JINJA_CMETA_NODE *child = jinja_loop_fetch(provider, sequence);
    /* Jinja's missing singleton is also its empty lookahead marker. */
    if (child != NULL && !child->is_missing) sequence->loop_peek = child;
  }
  return sequence->loop_peek;
}

JINJA_CMETA_NODE *jinja_loop_advance(JINJA_CMETA_PROVIDER *provider,
                                          JINJA_CMETA_NODE *sequence) {
  size_t index = 0u;
  if (sequence->loop_current != NULL) {
    if (sequence->loop_current->loop_index >= UINT_MAX) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_CAPACITY);
      return NULL;
    }
    index = sequence->loop_current->loop_index + 1u;
  }
  JINJA_CMETA_NODE *child = sequence->loop_peek;
  if (child == NULL) child = jinja_loop_fetch(provider, sequence);
  if (child != NULL) {
    sequence->loop_peek = NULL;
    child->loop_index = index;
    sequence->loop_previous = sequence->loop_current;
    sequence->loop_current = child;
  }
  return child;
}

static JINJA_CMETA_NODE *jinja_loop_neighbor_node(JINJA_CMETA_PROVIDER *provider,
                                                  const JINJA_CMETA_NODE *loop, int previous) {
  JINJA_CMETA_NODE *neighbor;
  JINJA_CMETA_NODE *source;

  if (provider == NULL || loop == NULL || !loop->has_loop_info || loop->loop_sequence == NULL ||
      loop->loop_length == 0u || loop->loop_index >= loop->loop_length) {
    if (provider != NULL) jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
    return NULL;
  }
  if (previous) {
    if (loop->loop_index == 0u) return NULL;
    source = loop->loop_sequence->loop_previous;
  } else {
    source = jinja_loop_peek_node(provider, loop->loop_sequence);
  }
  if (source == NULL) return NULL;
  neighbor = jinja_provider_reserve(provider);
  if (neighbor == NULL) return NULL;
  *neighbor = *source;
  neighbor->parent = loop->parent;
  neighbor->loop_index = 0u;
  neighbor->loop_length = 0u;
  neighbor->loop_sequence = NULL;
  neighbor->has_loop_info = 0;
  return neighbor;
}

static JINJA_CMETA_STATUS jinja_loop_length(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_NODE *loop, size_t *length) {
  JINJA_CMETA_NODE *receiver = loop != NULL ? loop->loop_sequence : NULL;
  /* len(LoopContext) is the full source length, not its remaining count.
   * Follow sized receivers without consuming them; only unsized sources drain. */
  for (size_t depth = 0u; depth < provider->shared.semantics.node_capacity; ++depth) {
    if (loop == NULL || loop->loop_sequence == NULL) return JINJA_CMETA_ERR_RENDER;
    JINJA_CMETA_NODE *sequence = loop->loop_sequence;
    if (sequence->loop_length_known) {
      *length = sequence->loop_reported_length;
      receiver->loop_reported_length = *length;
      receiver->loop_length_known = 1;
      return JINJA_CMETA_OK;
    }
    int filtered = sequence->loop_state != NULL && sequence->loop_state->source != NULL;
    if (!filtered && sequence->iterator != NULL &&
        sequence->iterator->kind == JINJA_CMETA_ITERATOR_LOOP) {
      if (sequence->iterator->loop == NULL) return JINJA_CMETA_ERR_RENDER;
      loop = sequence->iterator->loop->loop_current;
      continue;
    }
    if (filtered || sequence->expression_kind == JINJA_CMETA_EXPRESSION_ITEMS) {
      JINJA_CMETA_STATUS status = jinja_iterator_cache_until(provider, sequence, SIZE_MAX);
      if (status != JINJA_CMETA_OK) return status;
      size_t produced = sequence->loop_current != NULL ? sequence->loop_current->loop_index + 1u : 0u;
      size_t peek = sequence->loop_peek != NULL ? 1u : 0u;
      if (produced > sequence->loop_next_index ||
          peek > sequence->loop_next_index - produced) return JINJA_CMETA_ERR_RENDER;
      size_t discarded = sequence->loop_next_index - produced - peek;
      if (discarded > sequence->iterator_cached_count) return JINJA_CMETA_ERR_RENDER;
      *length = sequence->iterator_cached_count - discarded;
    } else *length = loop->loop_length;
    sequence->loop_reported_length = *length;
    sequence->loop_length_known = 1;
    receiver->loop_reported_length = *length;
    receiver->loop_length_known = 1;
    return JINJA_CMETA_OK;
  }
  return JINJA_CMETA_ERR_CAPACITY;
}

static int jinja_loop_property_node(JINJA_CMETA_PROVIDER *provider,
                                    const JINJA_CMETA_NODE *loop, const char *name, size_t size,
                                    JINJA_CMETA_NODE *result) {
  int boolean = 0;
  int is_boolean = 0;
  size_t integer = 0u;
  size_t length = loop != NULL ? loop->loop_length : 0u;

  if (loop != NULL && loop->loop_sequence != NULL) {
    int needs_length = jinja_name_equal(name, size, "length") ||
                       jinja_name_equal(name, size, "revindex") ||
                       jinja_name_equal(name, size, "revindex0");
    if (needs_length) {
      JINJA_CMETA_STATUS status = jinja_loop_length(provider, loop, &length);
      if (status != JINJA_CMETA_OK) {
        jinja_provider_fail(provider, status);
        return 0;
      }
    }
  }

  if (loop == NULL || result == NULL || !loop->has_loop_info || loop->loop_length == 0u ||
      loop->loop_index >= loop->loop_length)
    return 0;
  if (jinja_name_equal(name, size, "index0")) integer = loop->loop_index;
  else if (jinja_name_equal(name, size, "index")) integer = loop->loop_index + 1u;
  else if (jinja_name_equal(name, size, "revindex0"))
    integer = length - loop->loop_index - 1u;
  else if (jinja_name_equal(name, size, "revindex")) integer = length - loop->loop_index;
  else if (jinja_name_equal(name, size, "length")) integer = length;
  else if (jinja_name_equal(name, size, "depth0") || jinja_name_equal(name, size, "depth")) {
    integer = loop->loop_sequence != NULL && loop->loop_sequence->loop_state != NULL
        ? loop->loop_sequence->loop_state->recursive_depth : 0u;
    if (jinja_name_equal(name, size, "depth")) ++integer;
  }
  else if (jinja_name_equal(name, size, "first")) {
    boolean = loop->loop_index == 0u;
    is_boolean = 1;
  } else if (jinja_name_equal(name, size, "last")) {
    boolean = jinja_loop_peek_node(provider, loop->loop_sequence) == NULL;
    if (provider->shared.status != JINJA_CMETA_OK) return 0;
    is_boolean = 1;
  } else {
    return 0;
  }
  *result = (JINJA_CMETA_NODE){0};
  result->parent = (JINJA_CMETA_NODE *)loop;
  if (is_boolean) {
    result->owned_bool = boolean != 0;
    result->object = &result->owned_bool;
    result->desc = &cmeta_data_bool;
    result->expression_kind = JINJA_CMETA_EXPRESSION_BOOL;
  } else {
    if (integer > (size_t)INT64_MAX) return 0;
    result->owned_integer = (int64_t)integer;
    result->object = &result->owned_integer;
    result->desc = &jinja_cmeta_integer_desc;
    result->expression_kind = JINJA_CMETA_EXPRESSION_INTEGER;
  }
  return 1;
}


JINJA_CMETA_STATUS jinja_loop_attribute(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *sequence, vstr name, JINJA_CMETA_VALUE *result) {
  if (sequence == NULL || sequence->loop_current == NULL) return JINJA_CMETA_ERR_RENDER;
  const JINJA_CMETA_NODE *loop = sequence->loop_current;
  *result = (JINJA_CMETA_VALUE){0};
  if (vstr_eq(name, vstr_from_cstr("cycle")) || vstr_eq(name, vstr_from_cstr("changed"))) {
    *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_CALLABLE, .callable = {.loop = sequence,
        .kind = vstr_eq(name, vstr_from_cstr("cycle"))
            ? JINJA_CMETA_EXPRESSION_LOOP_CYCLE : JINJA_CMETA_EXPRESSION_LOOP_CHANGED}};
    return JINJA_CMETA_OK;
  }
  if (vstr_eq(name, vstr_from_cstr("previtem")) || vstr_eq(name, vstr_from_cstr("nextitem"))) {
    JINJA_CMETA_NODE *neighbor = jinja_loop_neighbor_node(provider, loop,
        vstr_eq(name, vstr_from_cstr("previtem")));
    if (neighbor != NULL) *result = jinja_value_from_node(neighbor);
    return provider->shared.status;
  }
  JINJA_CMETA_NODE property;
  if (jinja_loop_property_node(provider, loop, name.data, name.len, &property)) {
    if (property.expression_kind == JINJA_CMETA_EXPRESSION_BOOL)
      *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_BOOL, .boolean = property.owned_bool};
    else
      *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_INTEGER, .integer = property.owned_integer};
  }
  return provider->shared.status;
}

/* Jinja names are borrowed spans and may contain embedded NUL bytes. CMeta's
 * canonical Reflection surface uses non-empty C strings, so only this policy
 * adapter materializes a terminated name. Field resolution, offset admission,
 * and the borrowed read remain owned by CMeta. */
JINJA_CMETA_STATUS jinja_resolve_path(JINJA_CMETA_PROVIDER *provider,
                                             JINJA_CMETA_NODE *context, vstr path,
                                             JINJA_CMETA_NODE *result, int *found) {
  JINJA_CMETA_NODE current = {0};
  size_t segment_start = 0u;
  int first = 1;

  if (provider == NULL || context == NULL || result == NULL || found == NULL ||
      !vstr_is_valid(path) || path.len == 0u)
    return JINJA_CMETA_ERR_RENDER;
  *found = 0;
  if (path.len == sizeof(JINJA_CMETA_CURRENT_LOOP_NAME) - 1u &&
      memcmp(path.data, JINJA_CMETA_CURRENT_LOOP_NAME,
             sizeof(JINJA_CMETA_CURRENT_LOOP_NAME) - 1u) == 0) {
    JINJA_CMETA_NODE *loop = jinja_nearest_loop_node(context);
    if (loop != NULL) {
      *result = *loop;
      *found = 1;
    }
    return JINJA_CMETA_OK;
  }
  if (path.len == 1u && path.data[0] == '.') {
    *result = *context;
    *found = 1;
    return JINJA_CMETA_OK;
  }
  if (path.len > 5u && memcmp(path.data, "loop.", 5u) == 0) {
    JINJA_CMETA_NODE *candidate;
    size_t property_end = 5u;
    for (candidate = context; candidate != NULL; candidate = candidate->parent) {
      if (!candidate->has_loop_info || candidate->is_loop_object) continue;
      while (property_end < path.len && path.data[property_end] != '.')
        ++property_end;
      if (jinja_name_equal(path.data + 5u, property_end - 5u, "previtem") ||
          jinja_name_equal(path.data + 5u, property_end - 5u, "nextitem")) {
        JINJA_CMETA_NODE *neighbor = jinja_loop_neighbor_node(
            provider, candidate, jinja_name_equal(path.data + 5u, property_end - 5u, "previtem"));
        if (neighbor == NULL) {
          if (provider->shared.status != JINJA_CMETA_OK) return provider->shared.status;
          return property_end == path.len ? JINJA_CMETA_OK : JINJA_CMETA_ERR_RENDER;
        }
        current = *neighbor;
      } else if (!jinja_loop_property_node(provider, candidate, path.data + 5u, property_end - 5u,
                                           &current)) {
        return provider->shared.status;
      }
      if (property_end == path.len) {
        *result = current;
        *found = 1;
        return JINJA_CMETA_OK;
      }
      segment_start = property_end + 1u;
      first = 0;
      break;
    }
  }

  while (segment_start < path.len) {
    const cmeta_data_desc *child_desc = NULL;
    const void *child = NULL;
    int child_found = 0;
    size_t segment_end = segment_start;
    while (segment_end < path.len && path.data[segment_end] != '.')
      ++segment_end;
    if (segment_end == segment_start) return JINJA_CMETA_ERR_RENDER;

    if (first) {
      JINJA_CMETA_NODE *candidate;
      JINJA_CMETA_NODE *binding = jinja_find_loop_alias(
          context, path.data + segment_start, segment_end - segment_start);
      if (binding != NULL) {
        current = *binding;
        if (segment_end == path.len) {
          *result = current;
          *found = 1;
          return JINJA_CMETA_OK;
        }
        segment_start = segment_end + 1u;
        first = 0;
        continue;
      }
      for (candidate = context; candidate != NULL; candidate = candidate->parent) {
        JINJA_CMETA_STATUS status;
        if (candidate == &provider->shared.nodes[0] && !provider->instance->root_visible) continue;
        if (candidate->expression_kind == JINJA_CMETA_EXPRESSION_CALL) continue;
        if (candidate->expression_kind == JINJA_CMETA_EXPRESSION_RANGE) {
          const int64_t *property = jinja_range_property(
              &candidate->range, path.data + segment_start, segment_end - segment_start);
          if (property != NULL) {
            current = (JINJA_CMETA_NODE){
                .object = property, .desc = &jinja_cmeta_integer_desc, .parent = candidate};
            break;
          }
        }
        if (!cmeta_data_desc_valid(candidate->desc) || candidate->object == NULL)
          return JINJA_CMETA_ERR_METADATA;
        if (candidate->desc->kind != CMETA_DATA_STRUCT) continue;
        status = jinja_struct_field_read(&provider->shared.field_name, provider->shared.memory, jinja_node_view(candidate),
            vstr_from_buf(path.data + segment_start, segment_end - segment_start),
            &child_desc, &child, &child_found);
        if (status != JINJA_CMETA_OK) return status;
        if (!child_found) continue;
        current.object = child;
        current.desc = child_desc;
        current.parent = candidate;
        break;
      }
      if (candidate == NULL)
        return segment_end == path.len ? JINJA_CMETA_OK : JINJA_CMETA_ERR_RENDER;
      first = 0;
    } else {
      if (current.expression_kind == JINJA_CMETA_EXPRESSION_RANGE) {
        JINJA_CMETA_VALUE member;
        JINJA_CMETA_NODE *value;
        if (!jinja_range_named_value(&current.range,
            vstr_from_buf(path.data + segment_start, segment_end - segment_start), &member))
          return segment_end == path.len ? JINJA_CMETA_OK : JINJA_CMETA_ERR_RENDER;
        value = jinja_provider_value_node(provider, &member, context);
        if (value == NULL) return provider->shared.status;
        current = *value;
      } else if (current.expression_kind == JINJA_CMETA_EXPRESSION_CALL) {
        return segment_end == path.len ? JINJA_CMETA_OK : JINJA_CMETA_ERR_RENDER;
      } else {
        if (!cmeta_data_desc_valid(current.desc) || current.object == NULL)
          return JINJA_CMETA_ERR_METADATA;
        if (current.desc->kind != CMETA_DATA_STRUCT)
          return segment_end == path.len ? JINJA_CMETA_OK : JINJA_CMETA_ERR_RENDER;
        {
          JINJA_CMETA_STATUS status = jinja_struct_field_read(&provider->shared.field_name, provider->shared.memory, jinja_node_view(&current),
              vstr_from_buf(path.data + segment_start, segment_end - segment_start),
              &child_desc, &child, &child_found);
          if (status != JINJA_CMETA_OK) return status;
        }
        if (!child_found)
          return segment_end == path.len ? JINJA_CMETA_OK : JINJA_CMETA_ERR_RENDER;
        current.object = child;
        current.desc = child_desc;
      }
    }

    if (segment_end == path.len) {
      *result = current;
      *found = 1;
      return JINJA_CMETA_OK;
    }
    segment_start = segment_end + 1u;
    if (segment_start == path.len) return JINJA_CMETA_ERR_RENDER;
  }
  return JINJA_CMETA_ERR_RENDER;
}

JINJA_CMETA_STATUS jinja_value_truthy(JINJA_CMETA_PROVIDER *provider,
                                             const JINJA_CMETA_VALUE *value, int *result) {
  if (provider == NULL || value == NULL || result == NULL) return JINJA_CMETA_ERR_RENDER;
  if (provider->shared.semantics.strict_undefined && value->kind == JINJA_CMETA_VALUE_UNDEFINED)
    return JINJA_CMETA_ERR_RENDER;
  switch (value->kind) {
  case JINJA_CMETA_VALUE_LOOP: {
    JINJA_CMETA_VALUE length;
    JINJA_CMETA_STATUS status = jinja_loop_attribute(provider, value->loop, vstr_from_cstr("length"), &length);
    if (status == JINJA_CMETA_OK) *result = length.integer != 0;
    return status;
  }
  case JINJA_CMETA_VALUE_CALLABLE:
  case JINJA_CMETA_VALUE_ITERATOR:
  case JINJA_CMETA_VALUE_NAMESPACE:
  case JINJA_CMETA_VALUE_CYCLER:
  case JINJA_CMETA_VALUE_JOINER:
  case JINJA_CMETA_VALUE_MODULE:
  case JINJA_CMETA_VALUE_TEMPLATE:
    *result = 1;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_MISSING:
    *result = 1;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_RANGE:
    *result = value->range.count != 0u;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_UNDEFINED:
  case JINJA_CMETA_VALUE_NONE:
    *result = 0;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_BOOL:
    *result = value->boolean != false;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_INTEGER:
    *result = value->integer != 0;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_FLOAT:
    *result = value->floating != 0.0;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_STRING:
    *result = value->string.len != 0u;
    return JINJA_CMETA_OK;
  case JINJA_CMETA_VALUE_BORROWED:
    *result = jinja_borrowed_truthy(provider, value->borrowed);
    return provider->shared.status;
  case JINJA_CMETA_VALUE_LIST:
  case JINJA_CMETA_VALUE_TUPLE:
  case JINJA_CMETA_VALUE_DICT:
    *result = value->collection_item_count != 0u;
    return JINJA_CMETA_OK;
  }
  return JINJA_CMETA_ERR_RENDER;
}

static JINJA_CMETA_NODE *jinja_provider_value_node_impl(JINJA_CMETA_PROVIDER *provider,
                                       const JINJA_CMETA_VALUE *value, JINJA_CMETA_NODE *context) {
  static const char empty[] = "";
  if (provider == NULL || value == NULL) return NULL;
  switch (value->kind) {
  case JINJA_CMETA_VALUE_MODULE:
  case JINJA_CMETA_VALUE_TEMPLATE: {
    JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
    if (node == NULL) return NULL;
    node->expression_kind = value->kind == JINJA_CMETA_VALUE_MODULE
        ? JINJA_CMETA_EXPRESSION_MODULE : JINJA_CMETA_EXPRESSION_SELF;
    node->template_context = value->template_context;
    node->instance = value->instance;
    node->parent = context;
    return node;
  }
  case JINJA_CMETA_VALUE_MISSING: {
    JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
    if (node == NULL) return NULL;
    node->is_missing = 1;
    node->parent = context;
    return node;
  }
  case JINJA_CMETA_VALUE_LOOP: {
    JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
    if (node == NULL) return NULL;
    node->is_loop_object = 1;
    node->loop_receiver = value->loop;
    node->parent = context;
    return node;
  }
  case JINJA_CMETA_VALUE_CALLABLE: {
    JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
    if (node == NULL) return NULL;
    node->expression_kind = JINJA_CMETA_EXPRESSION_CALL;
    node->callable = value->callable;
    node->parent = context;
    return node;
  }
  case JINJA_CMETA_VALUE_ITERATOR: {
    JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
    if (node == NULL) return NULL;
    node->iterator = value->iterator;
    node->expression_kind = JINJA_CMETA_EXPRESSION_ITEMS;
    node->owned_sequence = (cmeta_data_collection_view){0};
    node->object = &node->owned_sequence;
    node->desc = &cmeta_data_sequence;
    node->parent = context;
    return node;
  }
  case JINJA_CMETA_VALUE_UNDEFINED: {
    JINJA_CMETA_NODE *node = jinja_provider_string_node(provider, vstr_from_buf(empty, 0u), context);
    if (node != NULL) node->is_undefined = 1;
    return node;
  }
  case JINJA_CMETA_VALUE_RANGE: {
    JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
    if (node == NULL) return NULL;
    node->range = value->range;
    node->expression_kind = JINJA_CMETA_EXPRESSION_RANGE;
    node->owned_sequence = (cmeta_data_collection_view){0};
    node->object = &node->owned_sequence;
    node->desc = &cmeta_data_sequence;
    node->parent = context;
    return node;
  }
  case JINJA_CMETA_VALUE_NAMESPACE: {
    JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
    if (node == NULL) return NULL;
    node->namespace_dict = value->namespace_dict;
    node->expression_kind = JINJA_CMETA_EXPRESSION_NAMESPACE;
    node->parent = context;
    return node;
  }
  case JINJA_CMETA_VALUE_CYCLER:
  case JINJA_CMETA_VALUE_JOINER: {
    JINJA_CMETA_NODE *node = jinja_provider_reserve(provider);
    if (node == NULL) return NULL;
    node->helper = value->helper;
    node->expression_kind = value->kind == JINJA_CMETA_VALUE_CYCLER
        ? JINJA_CMETA_EXPRESSION_CYCLER : JINJA_CMETA_EXPRESSION_JOINER;
    node->parent = context;
    return node;
  }
  case JINJA_CMETA_VALUE_NONE: {
    JINJA_CMETA_NODE *node = jinja_provider_string_node(provider, vstr_from_buf("None", 4u), context);
    if (node != NULL) node->is_none = 1;
    return node;
  }
  case JINJA_CMETA_VALUE_BOOL:
    return jinja_provider_bool_node(provider, value->boolean, context);
  case JINJA_CMETA_VALUE_INTEGER:
    return jinja_provider_integer_node(provider, value->integer, context);
  case JINJA_CMETA_VALUE_FLOAT:
    return jinja_provider_float_node(provider, value->floating, context);
  case JINJA_CMETA_VALUE_STRING: {
    JINJA_CMETA_NODE *node = jinja_provider_string_node(provider, value->string, context);
    if (node != NULL) node->string_safe = value->string_safe;
    return node;
  }
  case JINJA_CMETA_VALUE_BORROWED:
    if (value->borrowed.desc->kind == CMETA_DATA_BOOL) {
      bool boolean;
      memcpy(&boolean, value->borrowed.object, sizeof(boolean));
      return jinja_provider_bool_node(provider, boolean, context);
    }
    return jinja_provider_node(provider, value->borrowed.object, value->borrowed.desc, context);
  case JINJA_CMETA_VALUE_LIST:
  case JINJA_CMETA_VALUE_TUPLE:
  case JINJA_CMETA_VALUE_DICT:
    return jinja_provider_collection_node(provider, value, context);
  }
  jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
  return NULL;
}


JINJA_CMETA_NODE *jinja_provider_value_node(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *value, JINJA_CMETA_NODE *context) {
  JINJA_CMETA_NODE *node = jinja_provider_value_node_impl(provider, value, context);
  if (node != NULL) node->value_identity = value->identity;
  return node;
}

static int jinja_borrowed_truthy(JINJA_CMETA_PROVIDER *provider, JINJA_CMETA_BORROWED_VIEW node) {
  if (node.object == NULL || !cmeta_data_desc_valid(node.desc)) {
    jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
    return 0;
  }
  switch (node.desc->kind) {
  case CMETA_DATA_BOOL: {
    bool value;
    memcpy(&value, node.object, sizeof(value));
    return value != false;
  }
  case CMETA_DATA_SINT: {
    int64_t value;
    JINJA_CMETA_STATUS status = jinja_read_signed(node, &value);
    if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
    return status == JINJA_CMETA_OK && value != 0;
  }
  case CMETA_DATA_UINT: {
    uint64_t value;
    JINJA_CMETA_STATUS status = jinja_read_unsigned(node, &value);
    if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
    return status == JINJA_CMETA_OK && value != 0u;
  }
  case CMETA_DATA_FLOAT: {
    double value;
    JINJA_CMETA_STATUS status = jinja_read_float(node, &value);
    if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
    return status == JINJA_CMETA_OK && value != 0.0;
  }
  case CMETA_DATA_STRING:
  case CMETA_DATA_BYTES: {
    const unsigned char *data = NULL;
    size_t size = 0u;
    cmeta_status status =
        cmeta_data_buffer_read(node.desc, node.object, provider->shared.semantics.max_string_bytes, &data, &size);
    if (status != CMETA_OK)
      jinja_provider_fail(provider, status == CMETA_CAPACITY_EXCEEDED ? JINJA_CMETA_ERR_CAPACITY
                                                                      : JINJA_CMETA_ERR_METADATA);
    return status == CMETA_OK && size != 0u;
  }
  case CMETA_DATA_ENUM: {
    int64_t value;
    cmeta_status status = cmeta_data_enum_read(node.desc, node.object, &value);
    if (status != CMETA_OK) jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
    return status == CMETA_OK && value != 0;
  }
  case CMETA_DATA_STRUCT:
    return 1;
  case CMETA_DATA_SEQUENCE:
  case CMETA_DATA_SET: {
    size_t count = 0u;
    JINJA_CMETA_STATUS status = jinja_collection_length(node, &count);
    if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
    return status == JINJA_CMETA_OK && count != 0u;
  }
  case CMETA_DATA_MAP: {
    size_t count = 0u;
    JINJA_CMETA_STATUS status =
        jinja_map_unique_count(&provider->shared.semantics, node, 0u, &count);
    if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
    return status == JINJA_CMETA_OK && count != 0u;
  }
  case CMETA_DATA_CUSTOM:
    jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
    return 0;
  default:
    jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
    return 0;
  }
}

JINJA_CMETA_NODE *jinja_iteration_child_at(JINJA_CMETA_NODE *node, unsigned index,
                                                 JINJA_CMETA_PROVIDER *provider) {
  if (node == NULL || provider->shared.status != JINJA_CMETA_OK) return NULL;
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_ITEMS ||
      (node->loop_state != NULL && node->loop_state->source != NULL)) {
    JINJA_CMETA_STATUS status = jinja_iterator_cache_until(provider, node, (size_t)index);
    if (status != JINJA_CMETA_OK) {
      jinja_provider_fail(provider, status);
      return NULL;
    }
    if ((size_t)index >= node->iterator_cached_count) return NULL;
    return jinja_provider_iteration_child(
        jinja_provider_value_node(provider, &node->iterator_cache[index], node->parent),
        (size_t)index, SIZE_MAX, node);
  }
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_RANGE) {
    if (node->range.count > UINT_MAX || node->range.count > provider->shared.semantics.node_capacity) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_CAPACITY);
      return NULL;
    }
    if ((uint64_t)index >= node->range.count) return NULL;
    return jinja_provider_iteration_child(
        jinja_provider_integer_node(provider, jinja_range_item(&node->range, index), node), index,
        (size_t)node->range.count, node);
  }
  if (node->expression_kind == JINJA_CMETA_EXPRESSION_DICT) {
    JINJA_CMETA_VALUE dict = {.kind = JINJA_CMETA_VALUE_DICT,
                              .collection_values = node->collection_values,
                              .collection_item_count = node->collection_item_count};
    JINJA_CMETA_VALUE key;
    JINJA_CMETA_STATUS status;
    if ((size_t)index >= node->owned_sequence.count) return NULL;
    status = jinja_dict_key_by_unique_index(&provider->shared.semantics, &dict, (size_t)index, 0u, &key);
    if (status != JINJA_CMETA_OK) {
      jinja_provider_fail(provider, status);
      return NULL;
    }
    return jinja_provider_iteration_child(
        jinja_provider_value_node(provider, &key, node->parent), (size_t)index,
        node->owned_sequence.count, node);
  }
  if (jinja_expression_is_collection(node->expression_kind)) {
    if ((size_t)index >= node->collection_item_count) return NULL;
    if (node->collection_values == NULL) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
      return NULL;
    }
    return jinja_provider_iteration_child(jinja_provider_value_node(provider,
                                                                    &node->collection_values[index],
                                                                    node->parent),
                                          (size_t)index, node->collection_item_count, node);
  }
  if (jinja_is_collection_desc(node->desc)) {
    JINJA_CMETA_COLLECTION_CURSOR *cursor = node->collection_cursor;
    const void *element = NULL;
    if (cursor == NULL) {
      cursor = (JINJA_CMETA_COLLECTION_CURSOR *)jinja_provider_zero(provider, 1u, sizeof(*cursor));
      if (cursor == NULL) return NULL;
      stl_status stored = STL_OK;
      if (provider->shared.collection_cursors == NULL) {
        const stl_allocator allocator = jinja_cmeta_memory_allocator(provider->shared.memory);
        stored = vec_alloc_new_bytes(sizeof(cursor), _Alignof(JINJA_CMETA_COLLECTION_CURSOR *),
            provider->shared.semantics.node_capacity, &allocator, &provider->shared.collection_cursors);
      }
      if (stored == STL_OK) stored = vec_alloc_push(provider->shared.collection_cursors, &cursor);
      if (stored != STL_OK) {
        jinja_cmeta_memory_drop(cursor);
        jinja_provider_fail(provider, jinja_cmeta_values_status(stored));
        return NULL;
      }
      node->collection_cursor = cursor;
      JINJA_CMETA_STATUS status = jinja_collection_borrow_begin(jinja_node_view(node), &cursor->borrow);
      if (status == JINJA_CMETA_OK)
        status = jinja_borrow_status(cmeta_data_collection_borrow_size(&cursor->borrow, &cursor->count));
      if (status != JINJA_CMETA_OK) {
        jinja_provider_fail(provider, status);
        return NULL;
      }
      if (cursor->count > (size_t)UINT_MAX || cursor->count > provider->shared.semantics.node_capacity) {
        jinja_provider_fail(provider, JINJA_CMETA_ERR_CAPACITY);
        return NULL;
      }
    }
    if ((size_t)index != cursor->index) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
      return NULL;
    }
    if (cursor->index == cursor->count) {
      size_t count;
      JINJA_CMETA_STATUS status = jinja_borrow_status(
          cmeta_data_collection_borrow_size(&cursor->borrow, &count));
      if (status != JINJA_CMETA_OK) jinja_provider_fail(provider, status);
      return NULL;
    }
    cmeta_gen_status generated = cmeta_data_collection_borrow_next(&cursor->borrow, &element);
    if ((generated != CMETA_GEN_VALUE && generated != CMETA_GEN_VALUE_AND_DONE) ||
        element == NULL || cursor->index >= cursor->count) {
      jinja_provider_fail(provider, JINJA_CMETA_ERR_METADATA);
      return NULL;
    }
    ++cursor->index;
    return jinja_provider_iteration_child(
        jinja_provider_node(provider, element, cursor->borrow.element, node),
        (size_t)index, cursor->count, node);
  }
  if (jinja_is_map_desc(node->desc)) {
    JINJA_CMETA_VALUE key;
    size_t count = 0u;
    JINJA_CMETA_STATUS status =
        jinja_map_unique_count(&provider->shared.semantics, jinja_node_view(node), 0u, &count);
    if (status != JINJA_CMETA_OK || count > (size_t)UINT_MAX ||
        count > provider->shared.semantics.node_capacity) {
      jinja_provider_fail(
          provider, status != JINJA_CMETA_OK ? status : JINJA_CMETA_ERR_CAPACITY);
      return NULL;
    }
    if ((size_t)index >= count) return NULL;
    status = jinja_map_key_by_unique_index(&provider->shared.semantics, jinja_node_view(node), (size_t)index, 0u, &key);
    if (status != JINJA_CMETA_OK) {
      jinja_provider_fail(provider, status);
      return NULL;
    }
    return jinja_provider_iteration_child(
        jinja_provider_value_node(provider, &key, node),
        (size_t)index, count, node);
  }
  jinja_provider_fail(provider, JINJA_CMETA_ERR_RENDER);
  return NULL;
}

JINJA_CMETA_NODE *jinja_loop_project(JINJA_CMETA_PROVIDER *provider,
    const JINJA_CMETA_VALUE *value, JINJA_CMETA_NODE *context, size_t opener,
    size_t recursive_depth) {
  const JINJA_CMETA_TEMPLATE *templ = provider->instance->templ;
  const JINJA_CMETA_INSTRUCTION *instruction = &templ->instructions[opener];
  JINJA_CMETA_NODE *node = jinja_provider_value_node(provider, value, context);
  if (node == NULL) return NULL;
  node->collection_cursor = NULL;
  node->loop_alias = templ->expressions[instruction->expression].loop_alias;
  if (!instruction->flag && !instruction->recursive) return node;
  JINJA_CMETA_NODE *projected = instruction->flag ? jinja_provider_reserve(provider) : node;
  if (projected == NULL) return NULL;
  JINJA_CMETA_LOOP_STATE *state = (JINJA_CMETA_LOOP_STATE *)jinja_provider_zero(provider, 1u, sizeof(*state));
  if (state == NULL) return NULL;
  *state = (JINJA_CMETA_LOOP_STATE){.next = provider->shared.loop_states,
      .instance = provider->instance, .template_context = provider->context,
      .activation = provider->activation, .lexical_scope = provider->lexical_scope,
      .source = instruction->flag ? node : NULL, .opener = opener,
      .autoescape = provider->autoescape, .context = context, .recursive_depth = recursive_depth};
  provider->shared.loop_states = state;
  projected->loop_state = state;
  projected->parent = context;
  projected->loop_alias = node->loop_alias;
  return projected;
}

void jinja_node_iteration_destroy(JINJA_CMETA_PROVIDER *provider) {
  while (provider->shared.loop_states != NULL) {
    JINJA_CMETA_LOOP_STATE *filter = provider->shared.loop_states;
    provider->shared.loop_states = filter->next;
    jinja_cmeta_memory_drop(filter);
  }
  for (size_t i = 0u; i < vec_size(vec_alloc_view(provider->shared.collection_cursors)); ++i) {
    JINJA_CMETA_COLLECTION_CURSOR *cursor = *(JINJA_CMETA_COLLECTION_CURSOR **)
        vec_alloc_at(provider->shared.collection_cursors, i);
    jinja_cmeta_memory_drop(cursor);
  }
  vec_alloc_destroy(provider->shared.collection_cursors);
}
