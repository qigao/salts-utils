#include "jinja_cmeta_iterator.h"
#include "jinja_cmeta_builtin.h"
#include "jinja_cmeta_output.h"
#include "jinja_cmeta_expression.h"
#include "jinja_cmeta_node.h"
#include "jinja_cmeta_scope.h"
#include "jinja_cmeta_borrow.h"
#include "jinja_cmeta_scalar.h"
#include "jinja_cmeta_value_ops.h"

#include <limits.h>
#include <math.h>
#include <string.h>

typedef struct JINJA_CMETA_TRANSFORM {
  struct JINJA_CMETA_TRANSFORM *next;
  JINJA_CMETA_ITERATION source;
  JINJA_CMETA_CALL_INPUT call;
  JINJA_CMETA_VALUE parts;
  JINJA_CMETA_VALUE *unique_seen;
  const JINJA_CMETA_VALUE *name, *default_value;
  JINJA_CMETA_NODE *context;
  JINJA_CMETA_EXPRESSION_KIND kind;
  size_t unique_count, unique_capacity;
  int case_sensitive;
  int prepared, done;
} JINJA_CMETA_TRANSFORM;

static JINJA_CMETA_STATUS jinja_slice_normalize(JINJA_CMETA_PROVIDER *provider,
                                                const JINJA_CMETA_VALUE *bounds, uint64_t length,
                                                JINJA_CMETA_RANGE *slice) {
  enum { SLICE_BOUND_COUNT = 3 };
  int64_t parts[SLICE_BOUND_COUNT] = {0, 0, 1};
  int omitted[SLICE_BOUND_COUNT];
  int64_t lower;
  int64_t upper;
  size_t i;
  if (bounds->kind != JINJA_CMETA_VALUE_TUPLE ||
      bounds->collection_item_count != SLICE_BOUND_COUNT || bounds->collection_values == NULL)
    return JINJA_CMETA_ERR_RENDER;
  if (length > INT64_MAX) return JINJA_CMETA_ERR_CAPACITY;
  for (i = 0u; i < SLICE_BOUND_COUNT; ++i) {
    int valid;
    JINJA_CMETA_STATUS status;
    const JINJA_CMETA_VALUE *part = &bounds->collection_values[i];
    omitted[i] = part->kind == JINJA_CMETA_VALUE_NONE;
    if (omitted[i]) continue;
    status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, part, &parts[i], &valid);
    if (status != JINJA_CMETA_OK) return status;
    if (!valid) return JINJA_CMETA_ERR_RENDER;
  }
  if (parts[2] == 0) return JINJA_CMETA_ERR_RENDER;
  lower = parts[2] < 0 ? -1 : 0;
  upper = parts[2] < 0 ? (int64_t)length - 1 : (int64_t)length;
  for (i = 0u; i < 2u; ++i) {
    if (omitted[i]) parts[i] = (i == 0u) == (parts[2] < 0) ? upper : lower;
    else {
      if (parts[i] < 0) parts[i] = parts[i] < -(int64_t)length ? lower : parts[i] + (int64_t)length;
      if (parts[i] < lower) parts[i] = lower;
      if (parts[i] > upper) parts[i] = upper;
    }
  }
  *slice = (JINJA_CMETA_RANGE){.start = parts[0], .stop = parts[1], .step = parts[2]};
  if ((slice->step > 0 && slice->start < slice->stop) ||
      (slice->step < 0 && slice->start > slice->stop)) {
    uint64_t distance = slice->step > 0 ? (uint64_t)slice->stop - (uint64_t)slice->start
                                        : (uint64_t)slice->start - (uint64_t)slice->stop;
    uint64_t stride = slice->step > 0 ? (uint64_t)slice->step : UINT64_C(0) - (uint64_t)slice->step;
    slice->count = UINT64_C(1) + (distance - UINT64_C(1)) / stride;
  }
  return JINJA_CMETA_OK;
}

static int jinja_slice_selects(const JINJA_CMETA_RANGE *slice, uint64_t position) {
  if (slice->count == 0u) return 0;
  if (slice->step > 0)
    return position >= (uint64_t)slice->start && position < (uint64_t)slice->stop &&
           (position - (uint64_t)slice->start) % (uint64_t)slice->step == 0u;
  return position <= (uint64_t)slice->start &&
         (slice->stop < 0 || position > (uint64_t)slice->stop) &&
         ((uint64_t)slice->start - position) % (UINT64_C(0) - (uint64_t)slice->step) == 0u;
}

/* Three linear scans: validate/count scalars, size output, copy selected whole scalars. */
static JINJA_CMETA_STATUS jinja_slice_string(JINJA_CMETA_PROVIDER *provider,
                                             const JINJA_CMETA_VALUE *base, vstr input,
                                             const JINJA_CMETA_VALUE *bounds,
                                             JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_RANGE slice;
  JINJA_CMETA_STATUS status;
  unicode_scalar scalar;
  size_t cursor = 0u;
  uint64_t count = 0u;
  size_t bytes = 0u;
  size_t output;
  char *destination;
  while (cursor < input.len) {
    if (unicode_utf8_next(input, &cursor, &scalar) != SALTS_UNICODE_OK)
      return JINJA_CMETA_ERR_METADATA;
    ++count;
  }
  status = jinja_slice_normalize(provider, bounds, count, &slice);
  if (status != JINJA_CMETA_OK) return status;
  if (!jinja_value_is_safe(base) && slice.step == 1 && slice.count == count) {
    *result = *base;
    return JINJA_CMETA_OK;
  }
  cursor = 0u;
  count = 0u;
  while (cursor < input.len) {
    if (unicode_utf8_next(input, &cursor, &scalar) != SALTS_UNICODE_OK)
      return JINJA_CMETA_ERR_METADATA;
    if (jinja_slice_selects(&slice, count)) bytes += scalar.byte_length;
    ++count;
  }
  if (!jinja_string_bytes_fit(provider, bytes))
    return JINJA_CMETA_ERR_CAPACITY;
  if (bytes == 0u) {
    *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING, .string = vstr_from_cstr("")};
    return JINJA_CMETA_OK;
  }
  if (provider->shared.output.slice_bytes == NULL) {
    provider->shared.output.slice_bytes = (char *)jinja_provider_allocate(provider, provider->shared.semantics.max_string_bytes, sizeof(char));
    if (provider->shared.output.slice_bytes == NULL) return provider->shared.status;
  }
  destination = provider->shared.output.slice_bytes + provider->shared.output.slice_byte_count;
  output = slice.step < 0 ? bytes : 0u;
  cursor = 0u;
  count = 0u;
  while (cursor < input.len) {
    if (unicode_utf8_next(input, &cursor, &scalar) != SALTS_UNICODE_OK)
      return JINJA_CMETA_ERR_METADATA;
    if (jinja_slice_selects(&slice, count)) {
      if (slice.step < 0) output -= scalar.byte_length;
      memcpy(destination + output, input.data + scalar.byte_offset, scalar.byte_length);
      if (slice.step > 0) output += scalar.byte_length;
    }
    ++count;
  }
  provider->shared.output.slice_byte_count += bytes;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
                                .string = vstr_from_buf(destination, bytes)};
  return JINJA_CMETA_OK;
}

/* Handles share a render-owned execution state, never a mutable VALUE slot. */
JINJA_CMETA_STATUS jinja_create_iterator(JINJA_CMETA_PROVIDER *provider,
                                              JINJA_CMETA_VALUE *operand,
                                              JINJA_CMETA_ITERATOR_KIND kind,
                                              JINJA_CMETA_VALUE *result) {
  if (provider->shared.collection_value_count >= jinja_value_slot_limit(provider))
    return JINJA_CMETA_ERR_CAPACITY;
  JINJA_CMETA_ITERATOR_STATE *source = (JINJA_CMETA_ITERATOR_STATE *)
      jinja_provider_zero(provider, 1u, sizeof(*source));
  if (source == NULL) return provider->shared.status;
  source->kind = kind;
  if (kind == JINJA_CMETA_ITERATOR_ITEMS || kind == JINJA_CMETA_ITERATOR_REVERSE)
    source->input = *operand;
  else if (kind == JINJA_CMETA_ITERATOR_LOOP)
    source->loop = operand->loop;
  source->next = provider->shared.iterator_owner.iterators;
  provider->shared.iterator_owner.iterators = source;
  ++provider->shared.iterator_owner.iterator_count;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_ITERATOR, .iterator = source};
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_batch_remaining_bound(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_BATCH *batch, size_t *count);
static JINJA_CMETA_STATUS jinja_transform_remaining_bound(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_TRANSFORM *transform, size_t *count);

JINJA_CMETA_STATUS jinja_iterator_remaining_bound(JINJA_CMETA_PROVIDER *provider,
                                                        const JINJA_CMETA_ITERATOR_STATE *source,
                                                        size_t *count) {
  if (source == NULL) return JINJA_CMETA_ERR_RENDER;
  if (source->kind == JINJA_CMETA_ITERATOR_TRANSFORM) {
    if (provider->shared.iterator_owner.iterator_depth >= provider->shared.max_render_depth) return JINJA_CMETA_ERR_CAPACITY;
    ++provider->shared.iterator_owner.iterator_depth;
    JINJA_CMETA_STATUS status = jinja_transform_remaining_bound(provider, source->transform, count);
    --provider->shared.iterator_owner.iterator_depth;
    return status;
  }
  if (source->kind == JINJA_CMETA_ITERATOR_SLICE) {
    const JINJA_CMETA_SLICER *slicer = source->slicer;
    if (slicer == NULL) return JINJA_CMETA_ERR_METADATA;
    if (slicer->initialized) {
      if (slicer->cursor > slicer->count) return JINJA_CMETA_ERR_METADATA;
      *count = slicer->count - slicer->cursor;
      return JINJA_CMETA_OK;
    }
    int64_t columns = 0;
    int valid = 0;
    JINJA_CMETA_STATUS status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, &slicer->columns, &columns, &valid);
    if (status == JINJA_CMETA_OK && valid && columns > 0 &&
        (uint64_t)columns <= provider->shared.semantics.node_capacity) {
      *count = (size_t)columns;
    } else {
      /* Invalid counts cannot yield a column, but next must validate input
       * before reporting their error. Negative counts also consume first. */
      *count = 1u;
    }
    return JINJA_CMETA_OK;
  }
  if (source->kind == JINJA_CMETA_ITERATOR_BATCH) {
    if (source->batch == NULL) return JINJA_CMETA_ERR_METADATA;
    if (provider->shared.iterator_owner.iterator_depth >= provider->shared.max_render_depth) return JINJA_CMETA_ERR_CAPACITY;
    ++provider->shared.iterator_owner.iterator_depth;
    JINJA_CMETA_STATUS status = jinja_batch_remaining_bound(provider, source->batch, count);
    --provider->shared.iterator_owner.iterator_depth;
    return status;
  }
  if (source->kind == JINJA_CMETA_ITERATOR_LOOP) {
    const JINJA_CMETA_NODE *sequence = source->loop;
    if (sequence == NULL || sequence->loop_current == NULL) return JINJA_CMETA_ERR_RENDER;
    size_t total = sequence->iterator_initialized ? sequence->iterator_cache_capacity
                                                  : sequence->loop_current->loop_length;
    if (sequence->loop_next_index > total) return JINJA_CMETA_ERR_RENDER;
    *count = total - sequence->loop_next_index;
    if (sequence->loop_peek != NULL) {
      if (*count == SIZE_MAX) return JINJA_CMETA_ERR_CAPACITY;
      ++*count;
    }
    return JINJA_CMETA_OK;
  }
  if (source->kind == JINJA_CMETA_ITERATOR_REVERSE) {
    if (source->input.kind != JINJA_CMETA_VALUE_LIST ||
        source->cursor > source->input.collection_item_count ||
        (source->input.collection_item_count != 0u && source->input.collection_values == NULL))
      return JINJA_CMETA_ERR_RENDER;
    *count = source->input.collection_item_count - source->cursor;
    return JINJA_CMETA_OK;
  }
  if (source->kind != JINJA_CMETA_ITERATOR_ITEMS) return JINJA_CMETA_ERR_RENDER;
  if (source->input.kind == JINJA_CMETA_VALUE_UNDEFINED) {
    *count = 0u;
    return JINJA_CMETA_OK;
  }
  if (source->input.kind != JINJA_CMETA_VALUE_DICT ||
      source->cursor > source->input.collection_item_count)
    return JINJA_CMETA_ERR_RENDER;
  *count = source->input.collection_item_count - source->cursor;
  return JINJA_CMETA_OK;
}

/* Single-render ownership: aliases advance the original sequence, while yielded
 * tuples retain that same receiver until render cleanup. No alias owns a cursor. */
static JINJA_CMETA_STATUS jinja_loop_iterator_next(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *sequence, JINJA_CMETA_VALUE *result, int *found) {
  enum { LOOP_PAIR_WIDTH = 2 };
  JINJA_CMETA_NODE *child;
  JINJA_CMETA_STATUS status;
  size_t offset;
  if (sequence == NULL || sequence->loop_current == NULL) return JINJA_CMETA_ERR_RENDER;
  child = jinja_loop_advance(provider, sequence);
  if (child == NULL) return provider->shared.status;
  offset = provider->shared.collection_value_count;
  if (offset > jinja_value_slot_limit(provider) ||
      LOOP_PAIR_WIDTH > jinja_value_slot_limit(provider) - offset)
    return JINJA_CMETA_ERR_CAPACITY;
  status = jinja_ensure_collection_storage(provider, LOOP_PAIR_WIDTH);
  if (status != JINJA_CMETA_OK) return status;
  (*jinja_cmeta_values_at(&provider->shared.values, offset)) =
      jinja_value_from_node(child);
  (*jinja_cmeta_values_at(&provider->shared.values, offset + 1u)) =
      (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_LOOP, .loop = sequence};
  provider->shared.collection_value_count += LOOP_PAIR_WIDTH;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_TUPLE,
      .collection_item_count = LOOP_PAIR_WIDTH,
      .collection_values = jinja_cmeta_values_at(&provider->shared.values, offset)};
  *found = 1;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_batch_next(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_BATCH *batch, JINJA_CMETA_VALUE *result, int *found);
static JINJA_CMETA_STATUS jinja_slicer_next(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_SLICER *slicer, JINJA_CMETA_VALUE *result, int *found);
static JINJA_CMETA_STATUS jinja_transform_next(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_TRANSFORM *transform, JINJA_CMETA_VALUE *result, int *found);

static JINJA_CMETA_STATUS jinja_iterator_next_impl(JINJA_CMETA_PROVIDER *provider,
                                            JINJA_CMETA_ITERATOR_STATE *source,
                                            JINJA_CMETA_VALUE *result, int *found) {
  enum { ITEM_PAIR_WIDTH = 2 };
  if (source != NULL && source->kind == JINJA_CMETA_ITERATOR_TRANSFORM) {
    if (provider->shared.iterator_owner.iterator_depth >= provider->shared.max_render_depth) return JINJA_CMETA_ERR_CAPACITY;
    ++provider->shared.iterator_owner.iterator_depth;
    JINJA_CMETA_STATUS status = jinja_transform_next(provider, source->transform, result, found);
    --provider->shared.iterator_owner.iterator_depth;
    return status;
  }
  if (source != NULL && source->kind == JINJA_CMETA_ITERATOR_SLICE) {
    if (provider->shared.iterator_owner.iterator_depth >= provider->shared.max_render_depth) return JINJA_CMETA_ERR_CAPACITY;
    ++provider->shared.iterator_owner.iterator_depth;
    JINJA_CMETA_STATUS status = jinja_slicer_next(provider, source->slicer, result, found);
    --provider->shared.iterator_owner.iterator_depth;
    return status;
  }
  size_t remaining;
  size_t position;
  if (source != NULL && source->kind == JINJA_CMETA_ITERATOR_BATCH) {
    if (provider->shared.iterator_owner.iterator_depth >= provider->shared.max_render_depth) return JINJA_CMETA_ERR_CAPACITY;
    ++provider->shared.iterator_owner.iterator_depth;
    JINJA_CMETA_STATUS batch_status = jinja_batch_next(provider, source->batch, result, found);
    --provider->shared.iterator_owner.iterator_depth;
    return batch_status;
  }
  JINJA_CMETA_STATUS status = jinja_iterator_remaining_bound(provider, source, &remaining);
  *found = 0;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
  if (status != JINJA_CMETA_OK || remaining == 0u) return status;
  if (source->kind == JINJA_CMETA_ITERATOR_LOOP)
    return jinja_loop_iterator_next(provider, source->loop, result, found);
  if (source->kind == JINJA_CMETA_ITERATOR_REVERSE) {
    *result = source->input.collection_values[remaining - 1u];
    ++source->cursor;
    *found = 1;
    return JINJA_CMETA_OK;
  }
  /* The existing dictionary equality policy gives O(n^2) traversal, bounded
     by expression/collection limits; duplicate keys keep their first position. */
  for (position = source->cursor; position < source->input.collection_item_count; ++position) {
    JINJA_CMETA_VALUE key;
    JINJA_CMETA_VALUE value;
    size_t offset;
    int first;
    int present;
    status = jinja_dict_entry_is_first(&provider->shared.semantics, &source->input, position, 0u, &first);
    if (status != JINJA_CMETA_OK) return status;
    if (!first) continue;
    offset = provider->shared.collection_value_count;
    if (offset > jinja_value_slot_limit(provider) ||
        ITEM_PAIR_WIDTH > jinja_value_slot_limit(provider) - offset)
      return JINJA_CMETA_ERR_CAPACITY;
    status = jinja_dict_entry_value(&provider->shared.semantics, &source->input, position, 0u, &key, &value);
    if (status != JINJA_CMETA_OK) return status;
    status = jinja_dict_lookup(&provider->shared.semantics, &source->input, &key, 0u, &value, &present);
    if (status != JINJA_CMETA_OK) return status;
    if (!present) return JINJA_CMETA_ERR_RENDER;
    JINJA_CMETA_STATUS storage_status = jinja_ensure_collection_storage(provider, ITEM_PAIR_WIDTH);
    if (storage_status != JINJA_CMETA_OK) return storage_status;
    (*jinja_cmeta_values_at(&provider->shared.values, offset)) = key;
    (*jinja_cmeta_values_at(&provider->shared.values, offset + 1u)) = value;
    provider->shared.collection_value_count += ITEM_PAIR_WIDTH;
    *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_TUPLE,
                                 .collection_item_count = ITEM_PAIR_WIDTH,
                                 .collection_values = jinja_cmeta_values_at(&provider->shared.values, offset)};
    source->cursor = position + 1u;
    *found = 1;
    return JINJA_CMETA_OK;
  }
  source->cursor = source->input.collection_item_count;
  return JINJA_CMETA_OK;
}


JINJA_CMETA_STATUS jinja_iterator_next(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_ITERATOR_STATE *source, JINJA_CMETA_VALUE *result, int *found) {
  JINJA_CMETA_STATUS status = jinja_iterator_next_impl(provider, source, result, found);
  return status == JINJA_CMETA_OK && *found ? jinja_value_identify(provider, result) : status;
}


/* The source cursor is authoritative. Cache only admitted values; length drains
 * on demand, while index/neighbor requests stop at the required admitted item.
 * Both rejected scans and retained values remain bounded by render budgets. */
static JINJA_CMETA_STATUS jinja_filtered_cache_until(JINJA_CMETA_PROVIDER *provider,
                                                    JINJA_CMETA_NODE *node, size_t index) {
  JINJA_CMETA_STATUS status;
  if (!node->iterator_initialized) {
    JINJA_CMETA_NODE *source = node->loop_state->source;
    size_t count;
    if (source->expression_kind == JINJA_CMETA_EXPRESSION_ITEMS) {
      status = jinja_iterator_remaining_bound(provider, source->iterator, &count);
      if (status != JINJA_CMETA_OK) return status;
    } else if (source->expression_kind == JINJA_CMETA_EXPRESSION_RANGE) {
      if (source->range.count > provider->shared.semantics.node_capacity) return JINJA_CMETA_ERR_CAPACITY;
      count = (size_t)source->range.count;
    } else if (jinja_expression_is_collection(source->expression_kind)) {
      count = source->collection_item_count;
    } else if (source->expression_kind == JINJA_CMETA_EXPRESSION_DICT) {
      count = source->owned_sequence.count;
    } else {
      if (source->object == NULL) return JINJA_CMETA_ERR_RENDER;
      if (jinja_is_collection_desc(source->desc))
        status = jinja_collection_length(jinja_node_view(source), &count);
      else if (jinja_is_map_desc(source->desc))
        status = jinja_map_unique_count(&provider->shared.semantics, jinja_node_view(source), 0u, &count);
      else
        return JINJA_CMETA_ERR_RENDER;
      if (status != JINJA_CMETA_OK) return status;
    }
    if (count > provider->shared.semantics.node_capacity) count = provider->shared.semantics.node_capacity;
    size_t offset = provider->shared.collection_value_count;
    if (offset > jinja_value_slot_limit(provider) ||
        count > jinja_value_slot_limit(provider) - offset) return JINJA_CMETA_ERR_CAPACITY;
    status = jinja_ensure_collection_storage(provider, count);
    if (status != JINJA_CMETA_OK) return status;
    node->iterator_cache = count ? jinja_cmeta_values_at(&provider->shared.values, offset) : NULL;
    node->iterator_cache_capacity = count;
    provider->shared.collection_value_count += count;
    node->iterator_initialized = 1;
  }
  while (!node->iterator_done && node->iterator_cached_count <= index) {
    if (node->loop_state->cursor > UINT_MAX) return JINJA_CMETA_ERR_CAPACITY;
    JINJA_CMETA_NODE *child = jinja_iteration_child_at(node->loop_state->source,
        (unsigned)node->loop_state->cursor, provider);
    if (provider->shared.status != JINJA_CMETA_OK) return provider->shared.status;
    if (child == NULL) {
      node->iterator_done = 1;
      break;
    }
    ++node->loop_state->cursor;
    JINJA_CMETA_VALUE item = jinja_value_from_node(child);
    JINJA_CMETA_VALUE test;
    int truth = 0;
    size_t target = node->loop_state->opener + 1u;
    status = jinja_scope_enter(provider);
    if (status != JINJA_CMETA_OK) return status;
    /* Lookahead can run inside the body: the predicate sees its lexical parent,
     * not body-local assignments. New target slots never overwrite live slots. */
    provider->instance = node->loop_state->instance;
    provider->context = node->loop_state->template_context;
    status = jinja_scope_at(provider, node->loop_state->opener,
        JINJA_CMETA_SCOPE_TEST, node->loop_state->activation);
    if (status != JINJA_CMETA_OK) {
      JINJA_CMETA_STATUS leave_status = jinja_scope_leave(provider);
      if (leave_status != JINJA_CMETA_OK) return leave_status;
      return status;
    }
    int body_autoescape = provider->autoescape;
    provider->autoescape = node->loop_state->autoescape;
    status = jinja_unpack_assignment(provider, &target, &item);
    if (status == JINJA_CMETA_OK)
      status = jinja_expression_value(provider, node->parent,
          provider->instance->templ->instructions[node->loop_state->opener].filter_expression, 0u, &test);
    if (status == JINJA_CMETA_OK) status = jinja_value_truthy(provider, &test, &truth);
    if (status == JINJA_CMETA_OK && truth) {
      target = node->loop_state->opener + 1u;
      status = jinja_assignment_result(provider, &target, 0u, &item);
    }
    provider->autoescape = body_autoescape;
    JINJA_CMETA_STATUS leave_status = jinja_scope_leave(provider);
    if (status != JINJA_CMETA_OK) return status;
    if (leave_status != JINJA_CMETA_OK) return leave_status;
    if (truth) {
      if (node->iterator_cached_count == node->iterator_cache_capacity) return JINJA_CMETA_ERR_CAPACITY;
      node->iterator_cache[node->iterator_cached_count++] = item;
    }
  }
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_iterator_cache_until(JINJA_CMETA_PROVIDER *provider,
                                                    JINJA_CMETA_NODE *node, size_t index) {
  JINJA_CMETA_STATUS status;
  if (node->loop_state != NULL && node->loop_state->source != NULL)
    return jinja_filtered_cache_until(provider, node, index);
  if (!node->iterator_initialized) {
    size_t count;
    status = jinja_iterator_remaining_bound(provider, node->iterator, &count);
    if (status != JINJA_CMETA_OK) return status;
    size_t offset = provider->shared.collection_value_count;
    if (count > provider->shared.semantics.node_capacity || offset > jinja_value_slot_limit(provider) ||
        count > jinja_value_slot_limit(provider) - offset)
      return JINJA_CMETA_ERR_CAPACITY;
    status = jinja_ensure_collection_storage(provider, count);
    if (status != JINJA_CMETA_OK) return status;
    node->iterator_cache = count != 0u ? jinja_cmeta_values_at(&provider->shared.values, offset) : NULL;
    node->iterator_cache_capacity = count;
    provider->shared.collection_value_count += count;
    node->iterator_initialized = 1;
  }
  while (!node->iterator_done && node->iterator_cached_count <= index) {
    JINJA_CMETA_VALUE item;
    int found;
    status = jinja_iterator_next(provider, node->iterator, &item, &found);
    if (status != JINJA_CMETA_OK) return status;
    if (!found) {
      node->iterator_done = 1;
      break;
    }
    if (node->iterator_cached_count >= node->iterator_cache_capacity)
      return JINJA_CMETA_ERR_RENDER;
    node->iterator_cache[node->iterator_cached_count++] = item;
  }
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_sequence_edge(JINJA_CMETA_PROVIDER *provider,
                                              JINJA_CMETA_VALUE *operand, int last,
                                              JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_VALUE key = {.kind = JINJA_CMETA_VALUE_INTEGER, .integer = last ? -1 : 0};
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
  if (operand->kind == JINJA_CMETA_VALUE_ITERATOR || operand->kind == JINJA_CMETA_VALUE_LOOP) {
    int found;
    return last ? JINJA_CMETA_ERR_RENDER
                : jinja_iterator_next(provider,
                    jinja_iterator_for_value(operand, &(JINJA_CMETA_ITERATOR_STATE){0}),
                    result, &found);
  }
  if (operand->kind == JINJA_CMETA_VALUE_UNDEFINED) return JINJA_CMETA_OK;
  if (operand->kind == JINJA_CMETA_VALUE_BORROWED &&
      jinja_is_collection_desc(operand->borrowed.desc)) {
    const void *element = NULL;
    const cmeta_data_desc *element_data = NULL;
    size_t count = 0u;
    size_t index;
    JINJA_CMETA_STATUS status = jinja_collection_length(operand->borrowed, &count);
    if (status != JINJA_CMETA_OK) return status;
    if (count == 0u) return JINJA_CMETA_OK;
    index = last ? count - 1u : 0u;
    status = jinja_collection_element_at(
        operand->borrowed, index, &element, &element_data, NULL);
    if (status != JINJA_CMETA_OK) return status;
    if (element == NULL || element_data == NULL) return JINJA_CMETA_ERR_METADATA;
    *result = (JINJA_CMETA_VALUE){
        .kind = JINJA_CMETA_VALUE_BORROWED,
        .borrowed = {.object = element, .desc = element_data}};
    return JINJA_CMETA_OK;
  }
  if (operand->kind == JINJA_CMETA_VALUE_BORROWED &&
      jinja_is_map_desc(operand->borrowed.desc)) {
    size_t count = 0u;
    JINJA_CMETA_STATUS status =
        jinja_map_unique_count(&provider->shared.semantics, operand->borrowed, 0u, &count);
    if (status != JINJA_CMETA_OK) return status;
    if (count == 0u) return JINJA_CMETA_OK;
    return jinja_map_key_by_unique_index(&provider->shared.semantics, operand->borrowed, last ? count - 1u : 0u, 0u, result);
  }
  if (operand->kind == JINJA_CMETA_VALUE_DICT) {
    size_t i;
    for (i = 0u; i < operand->collection_item_count; ++i) {
      int first;
      JINJA_CMETA_VALUE ignored;
      JINJA_CMETA_STATUS status = jinja_dict_entry_is_first(&provider->shared.semantics, operand, i, 0u, &first);
      if (status != JINJA_CMETA_OK) return status;
      if (!first) continue;
      status = jinja_dict_entry_value(&provider->shared.semantics, operand, i, 0u, result, &ignored);
      if (status != JINJA_CMETA_OK) return status;
      if (!last) break;
    }
    return JINJA_CMETA_OK;
  }
  if (!jinja_value_is_string(operand) && !jinja_value_is_collection(operand->kind) &&
      operand->kind != JINJA_CMETA_VALUE_RANGE)
    return JINJA_CMETA_ERR_RENDER;
  JINJA_CMETA_STATUS status = jinja_lookup_item(provider, operand, &key, 0u, result);
  /* first iterates characters; last uses indexing in upstream Jinja. */
  if (status == JINJA_CMETA_OK && !last && jinja_value_is_string(operand))
    result->string_safe = 0;
  return status;
}

JINJA_CMETA_STATUS jinja_value_length(JINJA_CMETA_PROVIDER *provider,
                                             JINJA_CMETA_VALUE *operand,
                                             JINJA_CMETA_VALUE *result) {
  uint64_t count = 0u;
  JINJA_CMETA_STATUS status = JINJA_CMETA_OK;
  if (operand->kind == JINJA_CMETA_VALUE_LOOP)
    return jinja_loop_attribute(provider, operand->loop, vstr_from_cstr("length"), result);
  if (jinja_value_is_string(operand)) {
    JINJA_CMETA_SCALAR scalar;
    unicode_scalar item;
    size_t cursor = 0u;
    status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, operand, &scalar);
    if (status != JINJA_CMETA_OK) return status;
    while (cursor < scalar.size) {
      if (unicode_utf8_next(vstr_from_buf((const char *)scalar.data, scalar.size), &cursor,
                                  &item) != SALTS_UNICODE_OK)
        return JINJA_CMETA_ERR_METADATA;
      ++count;
    }
  } else if (jinja_value_is_collection(operand->kind)) count = operand->collection_item_count;
  else if (operand->kind == JINJA_CMETA_VALUE_RANGE) count = operand->range.count;
  else if (operand->kind == JINJA_CMETA_VALUE_DICT) {
    size_t unique;
    status = jinja_dict_unique_count(&provider->shared.semantics, operand, 0u, &unique);
    if (status != JINJA_CMETA_OK) return status;
    count = unique;
  } else if (operand->kind == JINJA_CMETA_VALUE_BORROWED &&
             jinja_is_collection_desc(operand->borrowed.desc)) {
    size_t borrowed_count = 0u;
    status = jinja_collection_length(operand->borrowed, &borrowed_count);
    if (status != JINJA_CMETA_OK) return status;
    count = borrowed_count;
  } else if (operand->kind == JINJA_CMETA_VALUE_BORROWED &&
             jinja_is_map_desc(operand->borrowed.desc)) {
    size_t unique_count = 0u;
    status = jinja_map_unique_count(&provider->shared.semantics, operand->borrowed, 0u, &unique_count);
    if (status != JINJA_CMETA_OK) return status;
    count = unique_count;
  } else if (operand->kind != JINJA_CMETA_VALUE_UNDEFINED) return JINJA_CMETA_ERR_RENDER;
  if (count > INT64_MAX) return JINJA_CMETA_ERR_CAPACITY;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_INTEGER, .integer = (int64_t)count};
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_iteration_bound(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_ITERATION *iteration, size_t *count) {
  if (iteration->input.kind == JINJA_CMETA_VALUE_ITERATOR || iteration->input.kind == JINJA_CMETA_VALUE_LOOP)
    return jinja_iterator_remaining_bound(provider, jinja_iterator_for_value(&iteration->input, &(JINJA_CMETA_ITERATOR_STATE){0}), count);
  if (!iteration->initialized) {
    JINJA_CMETA_VALUE length;
    JINJA_CMETA_STATUS status = jinja_value_length(provider, &iteration->input, &length);
    if (status != JINJA_CMETA_OK) return status;
    iteration->length = (size_t)length.integer;
    iteration->initialized = 1;
  }
  if (iteration->length < iteration->position) return JINJA_CMETA_ERR_METADATA;
  *count = iteration->length - iteration->position;
  return JINJA_CMETA_OK;
}

/* SIZE_MAX means no possible equal-length boundary within the input quota. */
static JINJA_CMETA_STATUS jinja_batch_width(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_BATCH *batch, size_t *width) {
  const JINJA_CMETA_VALUE *value = &batch->linecount;
  *width = SIZE_MAX;
  if (value->kind != JINJA_CMETA_VALUE_BOOL && value->kind != JINJA_CMETA_VALUE_INTEGER &&
      value->kind != JINJA_CMETA_VALUE_FLOAT &&
      !(value->kind == JINJA_CMETA_VALUE_BORROWED && value->borrowed.desc != NULL &&
        (value->borrowed.desc->kind == CMETA_DATA_BOOL || value->borrowed.desc->kind == CMETA_DATA_SINT ||
         value->borrowed.desc->kind == CMETA_DATA_UINT || value->borrowed.desc->kind == CMETA_DATA_FLOAT)))
    return JINJA_CMETA_OK;
  JINJA_CMETA_SCALAR scalar;
  JINJA_CMETA_STATUS status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, value, &scalar);
  if (status != JINJA_CMETA_OK) return status;
  uint64_t integer = UINT64_MAX;
  if (scalar.kind == JINJA_CMETA_SCALAR_BOOL) integer = scalar.boolean;
  else if (scalar.kind == JINJA_CMETA_SCALAR_SINT && scalar.sint >= 0) integer = (uint64_t)scalar.sint;
  else if (scalar.kind == JINJA_CMETA_SCALAR_UINT) integer = scalar.uint;
  else if (scalar.kind == JINJA_CMETA_SCALAR_FLOAT && scalar.floating >= 0.0 &&
      scalar.floating <= (double)batch->source.max_items && floor(scalar.floating) == scalar.floating)
    integer = (uint64_t)scalar.floating;
  if (integer <= batch->source.max_items) *width = (size_t)integer;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_batch_remaining_bound(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_BATCH *batch, size_t *count) {
  *count = 0u;
  if (batch->done) return JINJA_CMETA_OK;
  size_t items, width;
  JINJA_CMETA_STATUS status = jinja_iteration_bound(provider, &batch->source, &items);
  if (status != JINJA_CMETA_OK) return status;
  if (batch->has_pending) {
    if (items == SIZE_MAX) return JINJA_CMETA_ERR_CAPACITY;
    ++items;
  }
  if (items == 0u) return JINJA_CMETA_OK;
  status = jinja_batch_width(provider, batch, &width);
  if (status != JINJA_CMETA_OK) return status;
  if (width == SIZE_MAX) *count = 1u;
  else if (width == 0u) *count = batch->has_pending ? 1u : 2u;
  else *count = items / width + (items % width != 0u);
  return JINJA_CMETA_OK;
}

/* One cursor per traversal; iterator inputs retain their shared consumption state. */
JINJA_CMETA_STATUS jinja_iteration_next(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_ITERATION *iteration, JINJA_CMETA_VALUE *item, int *found) {
  JINJA_CMETA_VALUE *input = &iteration->input;
  JINJA_CMETA_STATUS status;
  *found = 0;
  if (input->kind == JINJA_CMETA_VALUE_ITERATOR || input->kind == JINJA_CMETA_VALUE_LOOP) {
    status = jinja_iterator_next(provider,
        jinja_iterator_for_value(input, &(JINJA_CMETA_ITERATOR_STATE){0}), item, found);
  } else {
    if (!iteration->initialized) {
      JINJA_CMETA_VALUE length;
      status = jinja_value_length(provider, input, &length);
      if (status != JINJA_CMETA_OK) return status;
      iteration->length = (size_t)length.integer;
      iteration->initialized = 1;
    }
    if (iteration->position >= iteration->length) return JINJA_CMETA_OK;
    if (jinja_value_is_string(input)) {
      JINJA_CMETA_SCALAR string;
      unicode_scalar scalar;
      status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, input, &string);
      if (status != JINJA_CMETA_OK) return status;
      if (unicode_utf8_next(vstr_from_buf((const char *)string.data, string.size),
          &iteration->string_cursor, &scalar) != SALTS_UNICODE_OK) return JINJA_CMETA_ERR_METADATA;
      *item = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_STRING,
          .string = vstr_from_buf((const char *)string.data + scalar.byte_offset, scalar.byte_length)};
    } else if (input->kind == JINJA_CMETA_VALUE_DICT) {
      status = jinja_dict_key_by_unique_index(&provider->shared.semantics, input, iteration->position, 0u, item);
    } else if (input->kind == JINJA_CMETA_VALUE_BORROWED &&
               jinja_is_map_desc(input->borrowed.desc)) {
      status = jinja_map_key_by_unique_index(&provider->shared.semantics, input->borrowed, iteration->position, 0u, item);
    } else {
      JINJA_CMETA_VALUE key = {.kind = JINJA_CMETA_VALUE_INTEGER, .integer = (int64_t)iteration->position};
      status = jinja_lookup_item(provider, input, &key, 0u, item);
    }
    if (status == JINJA_CMETA_OK) *found = 1;
  }
  if (status != JINJA_CMETA_OK || !*found) return status;
  if (iteration->position >= iteration->max_items) return JINJA_CMETA_ERR_CAPACITY;
  ++iteration->position;
  return jinja_value_identify(provider, item);
}

static JINJA_CMETA_STATUS jinja_batch_append(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_BATCH *batch, JINJA_CMETA_VALUE **row, size_t *count,
    const JINJA_CMETA_VALUE *item) {
  if (*count >= batch->row_limit) return JINJA_CMETA_ERR_CAPACITY;
  if (*row == NULL) {
    size_t remaining, width;
    JINJA_CMETA_STATUS status = jinja_iteration_bound(provider, &batch->source, &remaining);
    if (status != JINJA_CMETA_OK) return status;
    status = jinja_batch_width(provider, batch, &width);
    if (status != JINJA_CMETA_OK) return status;
    if (width != 0u && width < batch->row_limit) batch->row_limit = width;
    /* Only a reachable positive width can require retained padding slots. */
    if ((batch->fill.kind == JINJA_CMETA_VALUE_NONE || width == 0u || width == SIZE_MAX) &&
        remaining < batch->row_limit)
      batch->row_limit = remaining + 1u;
    if (provider->shared.collection_value_count > jinja_value_slot_limit(provider) ||
        batch->row_limit > jinja_value_slot_limit(provider) - provider->shared.collection_value_count)
      return JINJA_CMETA_ERR_CAPACITY;
    status = jinja_ensure_collection_storage(provider, batch->row_limit);
    if (status != JINJA_CMETA_OK) return status;
    *row = jinja_cmeta_values_at(&provider->shared.values, provider->shared.collection_value_count);
    provider->shared.collection_value_count += batch->row_limit;
  }
  (*row)[(*count)++] = *item;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_batch_next(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_BATCH *batch, JINJA_CMETA_VALUE *result, int *found) {
  JINJA_CMETA_VALUE *row = NULL;
  size_t count = 0u;
  JINJA_CMETA_STATUS status;
  *found = 0;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
  if (batch == NULL) return JINJA_CMETA_ERR_METADATA;
  if (batch->done) return JINJA_CMETA_OK;
  if (batch->has_pending) {
    status = jinja_batch_append(provider, batch, &row, &count, &batch->pending);
    if (status != JINJA_CMETA_OK) return status;
    batch->has_pending = 0;
  }
  for (;;) {
    JINJA_CMETA_VALUE item;
    int present, equal;
    status = jinja_iteration_next(provider, &batch->source, &item, &present);
    if (status != JINJA_CMETA_OK) return status;
    JINJA_CMETA_VALUE size = {.kind = JINJA_CMETA_VALUE_INTEGER, .integer = (int64_t)count};
    if (!present) {
      batch->done = 1;
      if (count == 0u) return JINJA_CMETA_OK;
      if (batch->fill.kind != JINJA_CMETA_VALUE_NONE) {
        int less;
        status = jinja_compare_values(&provider->shared.semantics, &size, &batch->linecount,
            JINJA_CMETA_COMPARISON_LESS, 0u, &less);
        if (status != JINJA_CMETA_OK) return status;
        if (less) {
          JINJA_CMETA_SCALAR width;
          status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, &batch->linecount, &width);
          if (status != JINJA_CMETA_OK) return status;
          uint64_t target;
          if (width.kind == JINJA_CMETA_SCALAR_BOOL) target = width.boolean;
          else if (width.kind == JINJA_CMETA_SCALAR_UINT) target = width.uint;
          else if (width.kind == JINJA_CMETA_SCALAR_SINT && width.sint > 0) target = (uint64_t)width.sint;
          else return JINJA_CMETA_ERR_RENDER;
          if (target > batch->row_limit) return JINJA_CMETA_ERR_CAPACITY;
          while (count < target) {
            status = jinja_batch_append(provider, batch, &row, &count, &batch->fill);
            if (status != JINJA_CMETA_OK) return status;
          }
        }
      }
      break;
    }
    status = jinja_compare_values(&provider->shared.semantics, &size, &batch->linecount,
        JINJA_CMETA_COMPARISON_EQUAL, 0u, &equal);
    if (status != JINJA_CMETA_OK) return status;
    if (equal) {
      batch->pending = item;
      batch->has_pending = 1;
      break;
    }
    status = jinja_batch_append(provider, batch, &row, &count, &item);
    if (status != JINJA_CMETA_OK) return status;
  }
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_LIST,
      .collection_values = row, .collection_item_count = count};
  *found = 1;
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_batch_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand,
    const JINJA_CMETA_VALUE *width, const JINJA_CMETA_VALUE *fill, JINJA_CMETA_VALUE *result) {
  if (provider->shared.iterator_owner.batch_count >= provider->shared.semantics.node_capacity) return JINJA_CMETA_ERR_CAPACITY;
  JINJA_CMETA_BATCH *batch = (JINJA_CMETA_BATCH *)jinja_provider_zero(provider, 1u, sizeof(*batch));
  if (batch == NULL) return provider->shared.status;
  batch->source.input = *operand;
  batch->linecount = *width;
  batch->fill = fill != NULL ? *fill : (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_NONE};
  batch->row_limit = batch->source.max_items = provider->shared.semantics.node_capacity;
  if (width->kind == JINJA_CMETA_VALUE_INTEGER && width->integer > 0 &&
      (uint64_t)width->integer < batch->row_limit) batch->row_limit = (size_t)width->integer;
  else if (width->kind == JINJA_CMETA_VALUE_BOOL && width->boolean) batch->row_limit = 1u;
  else if (width->kind == JINJA_CMETA_VALUE_FLOAT && width->floating >= 1.0 &&
      width->floating < (double)batch->row_limit && floor(width->floating) == width->floating)
    batch->row_limit = (size_t)width->floating;
  JINJA_CMETA_STATUS status = jinja_create_iterator(provider, operand, JINJA_CMETA_ITERATOR_BATCH, result);
  if (status != JINJA_CMETA_OK) { jinja_cmeta_memory_drop(batch); return status; }
  result->iterator->batch = batch;
  batch->next = provider->shared.iterator_owner.batches;
  provider->shared.iterator_owner.batches = batch;
  ++provider->shared.iterator_owner.batch_count;
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_materialize_list(JINJA_CMETA_PROVIDER *provider,
                                                 JINJA_CMETA_VALUE *operand,
                                                 JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_VALUE length;
  JINJA_CMETA_SCALAR string = {0};
  size_t offset = provider->shared.collection_value_count;
  size_t cursor = 0u;
  size_t dictionary_position = 0u;
  size_t count;
  size_t i;
  JINJA_CMETA_STATUS status;
  if (operand->kind == JINJA_CMETA_VALUE_ITERATOR || operand->kind == JINJA_CMETA_VALUE_LOOP) {
    JINJA_CMETA_NODE consumer = {
        .iterator = jinja_iterator_for_value(operand, &(JINJA_CMETA_ITERATOR_STATE){0})};
    status = jinja_iterator_cache_until(provider, &consumer, SIZE_MAX);
    if (status != JINJA_CMETA_OK) return status;
    *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_LIST,
                                 .collection_item_count = consumer.iterator_cached_count,
                                 .collection_values = consumer.iterator_cache};
    return JINJA_CMETA_OK;
  }
  status = jinja_value_length(provider, operand, &length);
  if (status != JINJA_CMETA_OK) return status;
  if ((uint64_t)length.integer > provider->shared.semantics.node_capacity ||
      offset > jinja_value_slot_limit(provider) ||
      (uint64_t)length.integer > jinja_value_slot_limit(provider) - offset)
    return JINJA_CMETA_ERR_CAPACITY;
  count = (size_t)length.integer;
  if (jinja_value_is_string(operand)) {
    status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, operand, &string);
    if (status != JINJA_CMETA_OK) return status;
  }
  status = jinja_ensure_collection_storage(provider, count);
  if (status != JINJA_CMETA_OK) return status;
  provider->shared.collection_value_count += count;
  /* String decoding is linear; dictionary uniqueness uses the bounded existing key policy. */
  for (i = 0u; i < count; ++i) {
    JINJA_CMETA_VALUE *item = jinja_cmeta_values_at(&provider->shared.values, offset + i);
    if (jinja_value_is_string(operand)) {
      unicode_scalar scalar;
      if (unicode_utf8_next(vstr_from_buf((const char *)string.data, string.size), &cursor,
                                  &scalar) != SALTS_UNICODE_OK)
        return JINJA_CMETA_ERR_METADATA;
      *item = (JINJA_CMETA_VALUE){
          .kind = JINJA_CMETA_VALUE_STRING,
          .string =
              vstr_from_buf((const char *)string.data + scalar.byte_offset, scalar.byte_length)};
    } else if (operand->kind == JINJA_CMETA_VALUE_DICT) {
      int first = 0;
      JINJA_CMETA_VALUE ignored;
      while (dictionary_position < operand->collection_item_count) {
        status = jinja_dict_entry_is_first(&provider->shared.semantics, operand, dictionary_position, 0u, &first);
        if (status != JINJA_CMETA_OK) return status;
        if (first) break;
        ++dictionary_position;
      }
      if (!first) return JINJA_CMETA_ERR_RENDER;
      status = jinja_dict_entry_value(&provider->shared.semantics, operand, dictionary_position++, 0u, item, &ignored);
    } else if (operand->kind == JINJA_CMETA_VALUE_BORROWED &&
               jinja_is_map_desc(operand->borrowed.desc)) {
      status = jinja_map_key_by_unique_index(&provider->shared.semantics, operand->borrowed, i, 0u, item);
    } else {
      JINJA_CMETA_VALUE key = {.kind = JINJA_CMETA_VALUE_INTEGER, .integer = (int64_t)i};
      status = jinja_lookup_item(provider, operand, &key, 0u, item);
    }
    if (status != JINJA_CMETA_OK) return status;
    status = jinja_value_identify(provider, item);
    if (status != JINJA_CMETA_OK) return status;
  }
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_LIST,
                                .collection_item_count = count,
                                .collection_values =
                                    count != 0u ? jinja_cmeta_values_at(&provider->shared.values, offset) : NULL};
  return JINJA_CMETA_OK;
}

/* Input is snapshotted once on first consumption; each published column owns
 * stable VALUE slots. Total copy work is O(input items + columns). */
static JINJA_CMETA_STATUS jinja_slicer_next(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_SLICER *slicer, JINJA_CMETA_VALUE *result, int *found) {
  *found = 0;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
  if (slicer == NULL) return JINJA_CMETA_ERR_METADATA;
  if (!slicer->initialized) {
    JINJA_CMETA_VALUE input;
    JINJA_CMETA_STATUS status = jinja_materialize_list(provider, &slicer->input, &input);
    if (status != JINJA_CMETA_OK) return status;
    int64_t columns = 0;
    int valid = 0;
    status = jinja_lookup_integer_key(provider->shared.semantics.max_string_bytes, &slicer->columns, &columns, &valid);
    if (status != JINJA_CMETA_OK) return status;
    if (!valid || columns == 0) return JINJA_CMETA_ERR_RENDER;
    if (columns > 0 && (uint64_t)columns > provider->shared.semantics.node_capacity) return JINJA_CMETA_ERR_CAPACITY;
    slicer->input = input;
    slicer->count = columns > 0 ? (size_t)columns : 0u;
    slicer->initialized = 1;
  }
  if (slicer->cursor >= slicer->count) return JINJA_CMETA_OK;
  const size_t length = slicer->input.collection_item_count;
  const size_t base = length / slicer->count;
  const size_t extra = length % slicer->count;
  const size_t index = slicer->cursor;
  const size_t start = index * base + (index < extra ? index : extra);
  const size_t items = base + (index < extra);
  const int padding = slicer->fill.kind != JINJA_CMETA_VALUE_NONE && index >= extra;
  if (items > provider->shared.semantics.node_capacity || (padding && items == provider->shared.semantics.node_capacity))
    return JINJA_CMETA_ERR_CAPACITY;
  const size_t count = items + (size_t)padding;
  const size_t offset = provider->shared.collection_value_count;
  if (offset > jinja_value_slot_limit(provider) || count > jinja_value_slot_limit(provider) - offset)
    return JINJA_CMETA_ERR_CAPACITY;
  JINJA_CMETA_STATUS status = jinja_ensure_collection_storage(provider, count);
  if (status != JINJA_CMETA_OK) return status;
  if (items != 0u)
    memcpy(jinja_cmeta_values_at(&provider->shared.values, offset), slicer->input.collection_values + start,
        items * sizeof(JINJA_CMETA_VALUE));
  if (padding) (*jinja_cmeta_values_at(&provider->shared.values, offset + items)) = slicer->fill;
  provider->shared.collection_value_count += count;
  ++slicer->cursor;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_LIST,
      .collection_item_count = count,
      .collection_values = count != 0u ? jinja_cmeta_values_at(&provider->shared.values, offset) : NULL};
  *found = 1;
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_slicer_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, const JINJA_CMETA_VALUE *columns,
    const JINJA_CMETA_VALUE *fill, JINJA_CMETA_VALUE *result) {
  if (provider->shared.iterator_owner.slicer_count >= provider->shared.semantics.node_capacity) return JINJA_CMETA_ERR_CAPACITY;
  JINJA_CMETA_SLICER *slicer = (JINJA_CMETA_SLICER *)jinja_provider_zero(provider, 1u, sizeof(*slicer));
  if (slicer == NULL) return provider->shared.status;
  slicer->input = *operand;
  slicer->columns = *columns;
  slicer->fill = fill != NULL ? *fill : (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_NONE};
  JINJA_CMETA_STATUS status = jinja_create_iterator(provider, operand, JINJA_CMETA_ITERATOR_SLICE, result);
  if (status != JINJA_CMETA_OK) { jinja_cmeta_memory_drop(slicer); return status; }
  result->iterator->slicer = slicer;
  slicer->next = provider->shared.iterator_owner.slicers;
  provider->shared.iterator_owner.slicers = slicer;
  ++provider->shared.iterator_owner.slicer_count;
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_slice_value(JINJA_CMETA_PROVIDER *provider,
                                            JINJA_CMETA_VALUE *base,
                                            const JINJA_CMETA_VALUE *bounds, size_t depth,
                                            JINJA_CMETA_VALUE *result) {
  JINJA_CMETA_RANGE slice;
  JINJA_CMETA_STATUS status;
  uint64_t length;
  size_t offset;
  size_t i;
  if (base->kind == JINJA_CMETA_VALUE_STRING ||
      (base->kind == JINJA_CMETA_VALUE_BORROWED && base->borrowed.desc != NULL &&
       base->borrowed.desc->kind == CMETA_DATA_STRING)) {
    JINJA_CMETA_SCALAR scalar;
    status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, base, &scalar);
    if (status != JINJA_CMETA_OK) return status;
    status = jinja_slice_string(provider, base, vstr_from_buf((const char *)scalar.data, scalar.size),
                                bounds, result);
    if (status == JINJA_CMETA_OK) result->string_safe = jinja_value_is_safe(base);
    return status;
  }
  if (base->kind == JINJA_CMETA_VALUE_RANGE) length = base->range.count;
  else if (jinja_value_is_collection(base->kind)) length = base->collection_item_count;
  else if (base->kind == JINJA_CMETA_VALUE_BORROWED && jinja_is_sequence_desc(base->borrowed.desc)) {
    size_t borrowed_count = 0u;
    status = jinja_collection_length(base->borrowed, &borrowed_count);
    if (status != JINJA_CMETA_OK) return status;
    length = borrowed_count;
  } else return JINJA_CMETA_ERR_RENDER;
  status = jinja_slice_normalize(provider, bounds, length, &slice);
  if (status != JINJA_CMETA_OK) return status;
  if (base->kind == JINJA_CMETA_VALUE_TUPLE && slice.step == 1 && slice.count == length) {
    *result = *base;
    return JINJA_CMETA_OK;
  }
  if (base->kind == JINJA_CMETA_VALUE_RANGE) {
    int64_t start;
    int64_t stop;
    int64_t step;
    status = jinja_checked_multiply(base->range.step, slice.step, &step);
    if (status != JINJA_CMETA_OK) return status;
    status = jinja_checked_multiply(base->range.step, slice.start, &start);
    if (status != JINJA_CMETA_OK) return status;
    status = jinja_checked_add(base->range.start, start, &start);
    if (status != JINJA_CMETA_OK) return status;
    status = jinja_checked_multiply(base->range.step, slice.stop, &stop);
    if (status != JINJA_CMETA_OK) return status;
    status = jinja_checked_add(base->range.start, stop, &stop);
    if (status != JINJA_CMETA_OK) return status;
    if (provider->shared.range_identity == SIZE_MAX) return JINJA_CMETA_ERR_CAPACITY;
    *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_RANGE,
        .range = {.start = start, .stop = stop, .step = step, .count = slice.count,
                  .identity = ++provider->shared.range_identity}};
    return JINJA_CMETA_OK;
  }
  if (provider->shared.collection_value_count > jinja_value_slot_limit(provider) ||
      slice.count > jinja_value_slot_limit(provider) - provider->shared.collection_value_count)
    return JINJA_CMETA_ERR_CAPACITY;
  status = jinja_ensure_collection_storage(provider, (size_t)slice.count);
  if (status != JINJA_CMETA_OK) return status;
  offset = provider->shared.collection_value_count;
  provider->shared.collection_value_count += (size_t)slice.count;
  for (i = 0u; i < (size_t)slice.count; ++i) {
    JINJA_CMETA_VALUE key = {.kind = JINJA_CMETA_VALUE_INTEGER,
                             .integer = jinja_range_item(&slice, i)};
    status = jinja_lookup_item(provider, base, &key, depth + 1u,
                               jinja_cmeta_values_at(&provider->shared.values, offset + i));
    if (status != JINJA_CMETA_OK) return status;
  }
  *result = (JINJA_CMETA_VALUE){
      .kind =
          base->kind == JINJA_CMETA_VALUE_TUPLE ? JINJA_CMETA_VALUE_TUPLE : JINJA_CMETA_VALUE_LIST,
      .collection_item_count = (size_t)slice.count,
      .collection_values = slice.count != 0u ? jinja_cmeta_values_at(&provider->shared.values, offset) : NULL};
  return JINJA_CMETA_OK;
}

JINJA_CMETA_STATUS jinja_reverse_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, JINJA_CMETA_VALUE *result) {
  static const JINJA_CMETA_VALUE parts[] = {
      {.kind = JINJA_CMETA_VALUE_NONE}, {.kind = JINJA_CMETA_VALUE_NONE},
      {.kind = JINJA_CMETA_VALUE_INTEGER, .integer = -1}};
  const JINJA_CMETA_VALUE bounds = {.kind = JINJA_CMETA_VALUE_TUPLE,
      .collection_values = parts, .collection_item_count = sizeof(parts) / sizeof(parts[0])};
  JINJA_CMETA_VALUE list;
  JINJA_CMETA_STATUS status;
  if (jinja_value_is_string(operand))
    return jinja_slice_value(provider, operand, &bounds, 0u, result);
  status = jinja_materialize_list(provider, operand, &list);
  if (status != JINJA_CMETA_OK) return status;
  if (operand->kind == JINJA_CMETA_VALUE_ITERATOR || operand->kind == JINJA_CMETA_VALUE_LOOP)
    return jinja_slice_value(provider, &list, &bounds, 0u, result);
  return jinja_create_iterator(provider, &list, JINJA_CMETA_ITERATOR_REVERSE, result);
}

JINJA_CMETA_STATUS jinja_unique_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_VALUE *operand, const JINJA_CMETA_VALUE *case_value,
    const JINJA_CMETA_VALUE *attribute, JINJA_CMETA_VALUE *result) {
  if (provider->shared.iterator_owner.transform_count >= provider->shared.semantics.node_capacity)
    return JINJA_CMETA_ERR_CAPACITY;
  JINJA_CMETA_TRANSFORM *transform = (JINJA_CMETA_TRANSFORM *)jinja_provider_zero(provider, 1u,
      sizeof(*transform));
  if (transform == NULL) return provider->shared.status;
  transform->source.input = *operand;
  transform->source.max_items = provider->shared.semantics.node_capacity;
  transform->kind = JINJA_CMETA_EXPRESSION_UNIQUE;
  transform->prepared = 1;
  if (case_value != NULL) {
    JINJA_CMETA_STATUS status = jinja_value_truthy(provider, case_value, &transform->case_sensitive);
    if (status != JINJA_CMETA_OK) { jinja_cmeta_memory_drop(transform); return status; }
  }
  JINJA_CMETA_STATUS status = jinja_attribute_parts(provider, attribute, &transform->parts);
  if (status != JINJA_CMETA_OK) { jinja_cmeta_memory_drop(transform); return status; }
  transform->unique_capacity = provider->shared.semantics.node_capacity;
  if (transform->unique_capacity != 0u) {
    transform->unique_seen = (JINJA_CMETA_VALUE *)jinja_provider_zero(provider,
        transform->unique_capacity, sizeof(*transform->unique_seen));
    if (transform->unique_seen == NULL) { jinja_cmeta_memory_drop(transform); return provider->shared.status; }
  }
  transform->next = provider->shared.iterator_owner.transforms;
  provider->shared.iterator_owner.transforms = transform;
  ++provider->shared.iterator_owner.transform_count;
  status = jinja_create_iterator(provider, operand, JINJA_CMETA_ITERATOR_TRANSFORM, result);
  if (status == JINJA_CMETA_OK) result->iterator->transform = transform;
  return status;
}

JINJA_CMETA_STATUS jinja_transform_value(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_NODE *context, JINJA_CMETA_EXPRESSION_KIND kind, JINJA_CMETA_VALUE *operand,
    const JINJA_CMETA_CALL_INPUT *input, JINJA_CMETA_VALUE *result) {
  const size_t offset = provider->shared.collection_value_count;
  if (provider->shared.iterator_owner.transform_count >= provider->shared.semantics.node_capacity ||
      input->count >= jinja_value_slot_limit(provider) - offset)
    return JINJA_CMETA_ERR_CAPACITY;
  /* The iterator owner is charged separately; retain only actual arguments. */
  JINJA_CMETA_STATUS status = jinja_ensure_collection_storage(provider, input->count);
  if (status != JINJA_CMETA_OK) return status;
  JINJA_CMETA_TRANSFORM *transform = (JINJA_CMETA_TRANSFORM *)jinja_provider_zero(provider, 1u, sizeof(*transform));
  if (transform == NULL) return provider->shared.status;
  transform->source.input = *operand;
  transform->source.max_items = provider->shared.semantics.node_capacity;
  transform->context = context;
  transform->kind = kind;
  transform->parts = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_LIST};
  transform->call = *input;
  transform->call.values = input->count != 0u ?
      jinja_cmeta_values_at(&provider->shared.values, offset) : NULL;
  if (input->count != 0u)
    memcpy(transform->call.values, input->values, input->count * sizeof(*input->values));
  provider->shared.collection_value_count += input->count;
  transform->next = provider->shared.iterator_owner.transforms;
  provider->shared.iterator_owner.transforms = transform;
  ++provider->shared.iterator_owner.transform_count;
  status = jinja_create_iterator(provider, operand, JINJA_CMETA_ITERATOR_TRANSFORM, result);
  if (status == JINJA_CMETA_OK) result->iterator->transform = transform;
  return status;
}

static JINJA_CMETA_STATUS jinja_transform_prepare(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_TRANSFORM *transform) {
  if (transform->prepared) return JINJA_CMETA_OK;
  int truthy;
  JINJA_CMETA_STATUS status = jinja_value_truthy(provider, &transform->source.input, &truthy);
  if (status != JINJA_CMETA_OK) return status;
  if (!truthy) {
    transform->prepared = transform->done = 1;
    return JINJA_CMETA_OK;
  }
  JINJA_CMETA_CALL_INPUT *call = &transform->call;
  const JINJA_CMETA_VALUE *attribute = NULL;
  size_t skip = 0u;
  if (transform->kind == JINJA_CMETA_EXPRESSION_MAP) {
    if (call->positional == 0u) {
      for (size_t i = 0u; i < call->count; ++i) {
        if (jinja_name_equal(call->keywords[i].data, call->keywords[i].len, "attribute"))
          attribute = &call->values[i];
        else if (jinja_name_equal(call->keywords[i].data, call->keywords[i].len, "default")) {
          if (call->values[i].kind != JINJA_CMETA_VALUE_NONE)
            transform->default_value = &call->values[i];
        } else return JINJA_CMETA_ERR_RENDER;
      }
      if (attribute == NULL) return JINJA_CMETA_ERR_RENDER;
    }
  } else if (transform->kind == JINJA_CMETA_EXPRESSION_SELECTATTR ||
             transform->kind == JINJA_CMETA_EXPRESSION_REJECTATTR) {
    if (call->positional == 0u) return JINJA_CMETA_ERR_RENDER;
    attribute = &call->values[skip++];
  }
  if (attribute != NULL) {
    status = jinja_attribute_parts(provider, attribute, &transform->parts);
    if (status != JINJA_CMETA_OK) return status;
  }
  if (call->positional > skip) transform->name = &call->values[skip++];
  if (skip != 0u) call->values += skip;
  call->count -= skip;
  call->positional -= skip;
  memmove(call->keywords, call->keywords + skip, call->count * sizeof(*call->keywords));
  transform->prepared = 1;
  return JINJA_CMETA_OK;
}

static JINJA_CMETA_STATUS jinja_transform_remaining_bound(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_TRANSFORM *transform, size_t *count) {
  JINJA_CMETA_STATUS status = jinja_transform_prepare(provider, transform);
  if (status != JINJA_CMETA_OK) return status;
  if (transform->done) { *count = 0u; return JINJA_CMETA_OK; }
  return jinja_iteration_bound(provider, &transform->source, count);
}

/* Selection scans only through the next match and yields the original item.
 * Mapping applies the same evaluated filter path used by direct template calls. */
static JINJA_CMETA_STATUS jinja_transform_next(JINJA_CMETA_PROVIDER *provider,
    JINJA_CMETA_TRANSFORM *transform, JINJA_CMETA_VALUE *result, int *found) {
  *found = 0;
  *result = (JINJA_CMETA_VALUE){.kind = JINJA_CMETA_VALUE_UNDEFINED};
  JINJA_CMETA_STATUS status = jinja_transform_prepare(provider, transform);
  if (status != JINJA_CMETA_OK || transform->done) return status;
  if (transform->kind == JINJA_CMETA_EXPRESSION_UNIQUE) {
    for (;;) {
      JINJA_CMETA_VALUE item;
      JINJA_CMETA_VALUE key;
      int present;
      int hashable = 0;
      int seen = 0;

      status = jinja_iteration_next(provider, &transform->source, &item, &present);
      if (status != JINJA_CMETA_OK) return status;
      if (!present) {
        transform->done = 1;
        return JINJA_CMETA_OK;
      }
      key = item;
      status = jinja_project_attribute(provider, &transform->parts, NULL, &key);
      if (status == JINJA_CMETA_OK && !transform->case_sensitive && jinja_value_is_string(&key))
        status = jinja_case_value(provider, &key, SALTS_UNICODE_CASE_LOWER, &key);
      if (status == JINJA_CMETA_OK) status = jinja_dict_key_hashable(&provider->shared.semantics, &key, &hashable);
      if (status != JINJA_CMETA_OK) return status;
      if (!hashable) return JINJA_CMETA_ERR_RENDER;
      for (size_t i = 0u; i < transform->unique_count; ++i) {
        int equal = 0;
        status = jinja_container_equal(&provider->shared.semantics, &transform->unique_seen[i], &key, 0u, &equal);
        if (status != JINJA_CMETA_OK) return status;
        if (equal) {
          seen = 1;
          break;
        }
      }
      if (seen) continue;
      if (transform->unique_count == transform->unique_capacity) return JINJA_CMETA_ERR_CAPACITY;
      transform->unique_seen[transform->unique_count++] = key;
      *result = item;
      *found = 1;
      return JINJA_CMETA_OK;
    }
  }
  for (;;) {
    JINJA_CMETA_VALUE item, projected;
    int present, selected;
    status = jinja_iteration_next(provider, &transform->source, &item, &present);
    if (status != JINJA_CMETA_OK) return status;
    if (!present) { transform->done = 1; return JINJA_CMETA_OK; }
    projected = item;
    status = jinja_project_attribute(provider, &transform->parts, transform->default_value, &projected);
    if (status != JINJA_CMETA_OK) return status;
    if (transform->name != NULL) {
      if (!jinja_value_is_string(transform->name)) return JINJA_CMETA_ERR_RENDER;
      JINJA_CMETA_SCALAR scalar;
      status = jinja_scalar_from_value(provider->shared.semantics.max_string_bytes, transform->name, &scalar);
      if (status != JINJA_CMETA_OK) return status;
      const vstr name = vstr_from_buf((const char *)scalar.data, scalar.size);
      if (transform->kind == JINJA_CMETA_EXPRESSION_MAP) {
        JINJA_CMETA_EXPRESSION_KIND kind;
        if (!jinja_builtin_filter_kind(name, &kind)) kind = JINJA_CMETA_EXPRESSION_HOST_FILTER;
        status = jinja_apply_filter(provider, transform->context, kind, name,
            &projected, &transform->call, result);
        if (status == JINJA_CMETA_OK) *found = 1;
        return status;
      }
      JINJA_CMETA_TEST_KIND test;
      if (!jinja_builtin_test_kind(name, &test)) test = JINJA_CMETA_TEST_HOST;
      status = jinja_apply_test(provider, test, name, &projected, &transform->call, 0u, &projected);
      if (status != JINJA_CMETA_OK) return status;
    }
    if (transform->kind == JINJA_CMETA_EXPRESSION_MAP) {
      *result = projected;
      *found = 1;
      return JINJA_CMETA_OK;
    }
    status = jinja_value_truthy(provider, &projected, &selected);
    if (status != JINJA_CMETA_OK) return status;
    if (transform->kind == JINJA_CMETA_EXPRESSION_REJECT ||
        transform->kind == JINJA_CMETA_EXPRESSION_REJECTATTR) selected = !selected;
    if (selected) {
      *result = item;
      *found = 1;
      return JINJA_CMETA_OK;
    }
  }
}

void jinja_iterator_owner_destroy(JINJA_CMETA_ITERATOR_OWNER *owner) {
  while (owner->iterators != NULL) {
    JINJA_CMETA_ITERATOR_STATE *iterator = owner->iterators;
    owner->iterators = iterator->next;
    jinja_cmeta_memory_drop(iterator);
  }
  while (owner->batches != NULL) {
    JINJA_CMETA_BATCH *batch = owner->batches;
    owner->batches = batch->next;
    jinja_cmeta_memory_drop(batch);
  }
  while (owner->transforms != NULL) {
    JINJA_CMETA_TRANSFORM *transform = owner->transforms;
    owner->transforms = transform->next;
    jinja_cmeta_memory_drop(transform->unique_seen);
    jinja_cmeta_memory_drop(transform);
  }
  while (owner->slicers != NULL) {
    JINJA_CMETA_SLICER *slicer = owner->slicers;
    owner->slicers = slicer->next;
    jinja_cmeta_memory_drop(slicer);
  }
}
