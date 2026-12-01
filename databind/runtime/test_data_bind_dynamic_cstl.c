#include "data_bind_internal.h"
#include "data_bind_cmeta.h"
#include "tinytest.h"

#include <stdint.h>
#include <string.h>

typedef struct reentrant_cancel_context {
  data_bind_stream_t *stream;
  size_t calls;
  DataBindStatus cancel_status;
} reentrant_cancel_context_t;

typedef struct identity_callback_context {
  size_t calls;
  int all_attached;
} identity_callback_context_t;

static const char DATA_BIND_SET_INT_SCHEMA[] =
    "message NumberSet { set<int32> ids; }";
static const char DATA_BIND_SET_INT_DUPLICATES_JSON[] =
    "{\"ids\":[3,1,3,2,1]}";
static const char DATA_BIND_SET_STRING_SCHEMA[] =
    "message StringSet { set<string> tags; }";
static const char DATA_BIND_SET_STRING_DUPLICATES_JSON[] =
    "{\"tags\":[\"alpha\",\"beta\",\"alpha\",\"beta\"]}";
static const char DATA_BIND_MAP_SCHEMA[] =
    "message Attributes { map<string,int32> attrs; }";
static const char DATA_BIND_MAP_JSON[] =
    "{\"attrs\":{\"z\":1,\"a\":2}}";
static const char DATA_BIND_RANGE_SCHEMA[] =
    "message RangeOwner { int32 id; list<int32> values; set<int32> ids; "
    "map<string,int32> attrs; }";
static const char DATA_BIND_RANGE_JSON[] =
    "{\"id\":7,\"values\":[10,20],\"ids\":[3,1],\"attrs\":{\"z\":1,\"a\":2}}";
static const char DATA_BIND_RECURSIVE_IDENTITY_SCHEMA[] =
    "enum Stage <uint8> { Idle = 0; Ready = 1; } "
    "composite Child { int32 label; } "
    "message Envelope { Child child; Stage stage; list<int32> children; "
    "set<string> tags; map<string,int32> by_name; string created; }";
static const char DATA_BIND_RECURSIVE_IDENTITY_JSON[] =
    "{\"child\":{\"label\":1},\"children\":[11],"
    "\"tags\":[\"alpha\"],\"by_name\":{\"first\":7},"
    "\"stage\":\"Ready\",\"created\":\"2026-09-16T10:11:12Z\"}";
static const char DATA_BIND_ROUTE_SCHEMA[] = "message RouteItem { int32 id; }";
static const char DATA_BIND_STREAM_IDENTITY_SCHEMA[] =
    "message StreamItem { int32 id; list<int32> values; }";

static int reachable_identities_are_attached(const DataBindValue *value) {
  size_t i;
  if (value == NULL || data_bind_value_type_identity(value) == NULL) return 0;
  if (value->kind == DATA_BIND_VALUE_OBJECT) {
    for (i = 0; i < vec_size(&value->data.object.fields); ++i) {
      const db_field_slot_t *field =
          (const db_field_slot_t *)vec_at_const(&value->data.object.fields, i);
      if (field == NULL || !reachable_identities_are_attached(field->value)) return 0;
    }
  } else if (value->kind == DATA_BIND_VALUE_LIST) {
    for (i = 0; i < vec_size(&value->data.sequence.values); ++i) {
      const db_owned_value_slot_t *slot =
          (const db_owned_value_slot_t *)vec_at_const(&value->data.sequence.values, i);
      if (slot == NULL || !reachable_identities_are_attached(slot->value)) return 0;
    }
  } else if (value->kind == DATA_BIND_VALUE_SET) {
    for (i = 0; i < vec_size(&value->data.set.ordered_values); ++i) {
      const db_owned_value_slot_t *slot =
          (const db_owned_value_slot_t *)vec_at_const(&value->data.set.ordered_values, i);
      if (slot == NULL || !reachable_identities_are_attached(slot->value)) return 0;
    }
  } else if (value->kind == DATA_BIND_VALUE_MAP) {
    for (i = 0; i < vec_size(&value->data.map.ordered_entries); ++i) {
      const db_map_entry_slot_t *entry =
          (const db_map_entry_slot_t *)vec_at_const(&value->data.map.ordered_entries, i);
      if (entry == NULL || !reachable_identities_are_attached(entry->key_value) ||
          !reachable_identities_are_attached(entry->value))
        return 0;
    }
  }
  return 1;
}

static int identities_are_semantically_equal(const DataBindValue *left,
                                              const DataBindValue *right) {
  size_t i;
  if (left == NULL || right == NULL || left->kind != right->kind ||
      data_bind_value_type_identity(left) == NULL ||
      data_bind_value_type_identity(right) == NULL ||
      !cmeta_type_identity_equal(data_bind_value_type_identity(left),
                                 data_bind_value_type_identity(right)))
    return 0;
  if (left->kind == DATA_BIND_VALUE_OBJECT) {
    if (vec_size(&left->data.object.fields) != vec_size(&right->data.object.fields)) return 0;
    for (i = 0; i < vec_size(&left->data.object.fields); ++i) {
      const db_field_slot_t *a =
          (const db_field_slot_t *)vec_at_const(&left->data.object.fields, i);
      const db_field_slot_t *b =
          (const db_field_slot_t *)vec_at_const(&right->data.object.fields, i);
      if (a == NULL || b == NULL || strcmp(a->name, b->name) != 0 ||
          !identities_are_semantically_equal(a->value, b->value))
        return 0;
    }
  } else if (left->kind == DATA_BIND_VALUE_LIST || left->kind == DATA_BIND_VALUE_SET) {
    const vec_t *a_values = left->kind == DATA_BIND_VALUE_LIST
                                ? &left->data.sequence.values
                                : &left->data.set.ordered_values;
    const vec_t *b_values = right->kind == DATA_BIND_VALUE_LIST
                                ? &right->data.sequence.values
                                : &right->data.set.ordered_values;
    if (vec_size(a_values) != vec_size(b_values)) return 0;
    for (i = 0; i < vec_size(a_values); ++i) {
      const db_owned_value_slot_t *a =
          (const db_owned_value_slot_t *)vec_at_const(a_values, i);
      const db_owned_value_slot_t *b =
          (const db_owned_value_slot_t *)vec_at_const(b_values, i);
      if (a == NULL || b == NULL || !identities_are_semantically_equal(a->value, b->value))
        return 0;
    }
  } else if (left->kind == DATA_BIND_VALUE_MAP) {
    if (vec_size(&left->data.map.ordered_entries) !=
        vec_size(&right->data.map.ordered_entries))
      return 0;
    for (i = 0; i < vec_size(&left->data.map.ordered_entries); ++i) {
      const db_map_entry_slot_t *a =
          (const db_map_entry_slot_t *)vec_at_const(&left->data.map.ordered_entries, i);
      const db_map_entry_slot_t *b =
          (const db_map_entry_slot_t *)vec_at_const(&right->data.map.ordered_entries, i);
      if (a == NULL || b == NULL ||
          !identities_are_semantically_equal(a->key_value, b->key_value) ||
          !identities_are_semantically_equal(a->value, b->value))
        return 0;
    }
  }
  return 1;
}

static DataBindRecordAction cancel_stream_from_callback(void *user_data,
                                                        const DataBindValue *record,
                                                        uint64_t record_index) {
  reentrant_cancel_context_t *context = (reentrant_cancel_context_t *)user_data;
  if (context == NULL || context->stream == NULL || record == NULL || record_index != 0u)
    return DATA_BIND_RECORD_ERROR;
  context->calls++;
  context->cancel_status = data_bind_stream_cancel(context->stream);
  return DATA_BIND_RECORD_CANCEL;
}

static DataBindRecordAction inspect_stream_identity(void *user_data,
                                                     const DataBindValue *record,
                                                     uint64_t record_index) {
  identity_callback_context_t *context = (identity_callback_context_t *)user_data;
  (void)record_index;
  if (context == NULL || record == NULL) return DATA_BIND_RECORD_ERROR;
  context->calls++;
  context->all_attached &= reachable_identities_are_attached(record);
  return DATA_BIND_RECORD_CONTINUE;
}

spec("data_bind dynamic CSTL storage") {
  group("positional Binary collection compatibility") {
    static DataBind *codec;
    static DataBindObject *source;
    static DataBindObject *decoded;
    static uint8_t *wire;
    static const char type[] = "CursorWire";
    static const char schema[] =
        "message CursorWire { uint16 prefix; list<uint32> values; int16 trailer;"
        " map<string,string> labels; uint32 suffix; }";
    static const char json[] =
        "{\"prefix\":4660,\"values\":[7,9],\"trailer\":-2,"
        "\"labels\":{\"z\":\"Z\",\"a\":\"\"},\"suffix\":2309737967}";
    static const uint8_t expected[] = {
        0x34u, 0x12u,
        2u, 0u, 0u, 0u, 7u, 0u, 0u, 0u, 9u, 0u, 0u, 0u,
        0xfeu, 0xffu,
        2u, 0u, 0u, 0u,
        1u, 0u, 0u, 0u, 'z', 1u, 0u, 0u, 0u, 'Z',
        1u, 0u, 0u, 0u, 'a', 0u, 0u, 0u, 0u,
        0xefu, 0xcdu, 0xabu, 0x89u};
    before_each() {
      codec = NULL;
      source = NULL;
      decoded = NULL;
      wire = NULL;
      check_equal(data_bind_create_from_text(schema, sizeof(schema) - 1u, &codec, NULL), DATA_BIND_OK);
      check_equal(data_bind_object_from(codec, type, DATA_BIND_FORMAT_JSON, json, sizeof(json) - 1u,
                             NULL, &source, NULL), DATA_BIND_OK);
    }
    after_each() {
      data_bind_binary_free(wire);
      data_bind_object_free(decoded);
      data_bind_object_free(source);
      data_bind_free(codec);
    }

    it("keeps trailing fixed fields after counted list and map payloads in exact wire order") {
      size_t length = 0u;
      uint8_t bounded[sizeof(expected)];
      check_equal(data_bind_object_serialize_bin(codec, source, &wire, &length, NULL), DATA_BIND_OK);
      check_equal(length, sizeof(expected));
      check_equal(wire, expected, sizeof(expected));
      check_equal(data_bind_object_serialize_bin_into(codec, source, bounded, sizeof(bounded),
                                                     &length, NULL), DATA_BIND_OK);
      check_equal(length, sizeof(expected));
      check_equal(bounded, expected, sizeof(expected));
      check_equal(data_bind_object_from(codec, type, DATA_BIND_FORMAT_BINARY, expected, sizeof(expected),
                             NULL, &decoded, NULL), DATA_BIND_OK);
      const DataBindValue *root = data_bind_object_value(decoded);
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_get(root, "prefix"), &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 4660);
        }
      }
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_get(root, "trailer"), &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, -2);
        }
      }
      const DataBindValue *values = data_bind_value_get(root, "values");
      check_equal(data_bind_value_count(values), (size_t)2u);
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(values, 1u), &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 9);
        }
      }
      const DataBindValue *labels = data_bind_value_get(root, "labels");
      check_equal(data_bind_value_count(labels), (size_t)2u);
      check_equal(data_bind_value_map_entry_at(labels, 0u).key, "z");
      check_equal(data_bind_value_map_entry_at(labels, 1u).key, "a");
      uint64_t suffix = 0u;
      check_equal(data_bind_value_get_uint64(data_bind_value_get(root, "suffix"), &suffix), DATA_BIND_OK);
      check_equal(suffix, UINT64_C(2309737967));
    }

    it("reports the exact required size without publishing into a short destination") {
      enum { SENTINEL = 0xa5u };
      uint8_t bounded[sizeof(expected)];
      uint8_t original[sizeof(expected)];
      size_t length = 0u;
      memset(bounded, SENTINEL, sizeof(bounded));
      memcpy(original, bounded, sizeof(original));
      check_equal(data_bind_object_serialize_bin_into(codec, source, bounded, sizeof(bounded) - 1u,
                                                     &length, NULL), DATA_BIND_ERR_BUFFER_TOO_SMALL);
      check_equal(length, sizeof(expected));
      check_equal(bounded, original, sizeof(original));
      check_equal(data_bind_object_serialize_bin_into(codec, source, bounded, sizeof(bounded),
                                                     &length, NULL), DATA_BIND_OK);
      check_equal(bounded, expected, sizeof(expected));
      check_equal(data_bind_object_from(codec, type, DATA_BIND_FORMAT_BINARY, expected, sizeof(expected) - 1u,
                             NULL, &decoded, NULL), DATA_BIND_ERR_PARSE);
      check_null(decoded);
    }
  }

  it("versions every borrowed container range and rejects traversal after mutation") {
    const cmeta_range_flags ordered_flags =
        CMETA_RANGE_SIZED | CMETA_RANGE_ORDERED | CMETA_RANGE_REUSABLE;
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindValue *root = NULL;
    const DataBindValue *values = NULL;
    const DataBindValue *ids = NULL;
    const DataBindValue *attrs = NULL;
    cmeta_range range = {0};
    cmeta_range_cursor cursor = {0};
    DataBindValueRef value_ref = {0};
    DataBindFieldRef field_ref = {0};
    DataBindMapEntryRef entry_ref = {0};

    check_equal(data_bind_create_from_text(DATA_BIND_RANGE_SCHEMA,
                                           strlen(DATA_BIND_RANGE_SCHEMA),
                                           &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      check_equal(data_bind_parse_json(codec, "RangeOwner", DATA_BIND_RANGE_JSON,
                                       strlen(DATA_BIND_RANGE_JSON), &root, &error),
                  DATA_BIND_OK);
    check_not_null(root);
    if (root != NULL) {
      values = data_bind_value_get(root, "values");
      ids = data_bind_value_get(root, "ids");
      attrs = data_bind_value_get(root, "attrs");
    }
    check_not_null(values);
    check_not_null(ids);
    check_not_null(attrs);

    if (root != NULL) {
      check_equal(data_bind_cmeta_range_init(root, DATA_BIND_CMETA_RANGE_FIELDS,
                                             &range),
                  DATA_BIND_OK);
      check_equal(range.flags, ordered_flags);
      check_not_null(range.current_version);
      check(range.version != UINT64_C(0));
      if (range.current_version != NULL)
        check_equal(range.version, range.current_version(range.object));
      check_equal(data_bind_internal_test_touch_generation(root), DATA_BIND_OK);
      check_equal(cmeta_range_next(&range, &cursor, &field_ref), CMETA_GEN_MUTATED);
      check_equal(cursor.index, (size_t)0u);
      check_null(field_ref.value);
    }

    if (values != NULL) {
      memset(&range, 0, sizeof(range));
      memset(&cursor, 0, sizeof(cursor));
      check_equal(data_bind_cmeta_range_init(values, DATA_BIND_CMETA_RANGE_VALUES,
                                             &range),
                  DATA_BIND_OK);
      check_equal(range.flags, ordered_flags);
      check_not_null(range.current_version);
      check(range.version != UINT64_C(0));
      if (range.current_version != NULL)
        check_equal(range.version, range.current_version(range.object));
      check_equal(data_bind_internal_test_touch_generation((DataBindValue *)values),
                  DATA_BIND_OK);
      check_equal(cmeta_range_next(&range, &cursor, &value_ref), CMETA_GEN_MUTATED);
      check_equal(cursor.index, (size_t)0u);
      check_null(value_ref.value);
    }

    if (ids != NULL) {
      memset(&range, 0, sizeof(range));
      memset(&cursor, 0, sizeof(cursor));
      check_equal(data_bind_cmeta_range_init(ids, DATA_BIND_CMETA_RANGE_VALUES,
                                             &range),
                  DATA_BIND_OK);
      check_equal(range.flags, ordered_flags | CMETA_RANGE_UNIQUE);
      check_not_null(range.current_version);
      check(range.version != UINT64_C(0));
      if (range.current_version != NULL)
        check_equal(range.version, range.current_version(range.object));
      check_equal(data_bind_internal_test_touch_generation((DataBindValue *)ids),
                  DATA_BIND_OK);
      check_equal(cmeta_range_next(&range, &cursor, &value_ref), CMETA_GEN_MUTATED);
      check_equal(cursor.index, (size_t)0u);
      check_null(value_ref.value);
    }

    if (attrs != NULL) {
      memset(&range, 0, sizeof(range));
      memset(&cursor, 0, sizeof(cursor));
      check_equal(data_bind_cmeta_range_init(attrs, DATA_BIND_CMETA_RANGE_MAP_ENTRIES,
                                             &range),
                  DATA_BIND_OK);
      check_equal(range.flags, ordered_flags);
      check_not_null(range.current_version);
      check(range.version != UINT64_C(0));
      if (range.current_version != NULL)
        check_equal(range.version, range.current_version(range.object));
      check_equal(data_bind_internal_test_touch_generation((DataBindValue *)attrs),
                  DATA_BIND_OK);
      check_equal(cmeta_range_next(&range, &cursor, &entry_ref), CMETA_GEN_MUTATED);
      check_equal(cursor.index, (size_t)0u);
      check_null(entry_ref.value);
    }

    data_bind_value_free(root);
    data_bind_free(codec);
  }

  it("preserves JSON map insertion order with ordered Map storage") {
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindValue *root = NULL;
    const DataBindValue *attrs = NULL;
    DataBindMapEntry first = {0};
    DataBindMapEntry second = {0};

    check_equal(data_bind_create_from_text(DATA_BIND_MAP_SCHEMA,
                                           strlen(DATA_BIND_MAP_SCHEMA),
                                           &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      check_equal(data_bind_parse_json(codec, "Attributes", DATA_BIND_MAP_JSON,
                                       strlen(DATA_BIND_MAP_JSON), &root, &error),
                  DATA_BIND_OK);

    if (root != NULL) attrs = data_bind_value_get(root, "attrs");
    check_not_null(attrs);
    if (attrs != NULL) {
      check_equal(data_bind_internal_storage_kind(attrs),
                  DB_INTERNAL_STORAGE_ORDERED_MAP);
      check_equal(data_bind_value_count(attrs), (size_t)2u);
      first = data_bind_value_map_entry_at(attrs, 0u);
      second = data_bind_value_map_entry_at(attrs, 1u);
      check_equal(first.key, "z");
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(first.value, &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 1);
        }
      }
      check_equal(second.key, "a");
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(second.value, &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 2);
        }
      }
    }

    data_bind_value_free(root);
    data_bind_free(codec);
  }

  it("replaces a duplicate binary map key without moving its first position") {
    static const uint8_t wire[] = {
        3, 0, 0, 0,
        1, 0, 0, 0, 'z', 1, 0, 0, 0,
        1, 0, 0, 0, 'a', 2, 0, 0, 0,
        1, 0, 0, 0, 'z', 9, 0, 0, 0};
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindObject *object = NULL;
    const DataBindValue *attrs = NULL;
    DataBindMapEntry first = {0};
    DataBindMapEntry second = {0};

    check_equal(data_bind_create_from_text(DATA_BIND_MAP_SCHEMA,
                                           strlen(DATA_BIND_MAP_SCHEMA),
                                           &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      check_equal(data_bind_object_from(codec, "Attributes", DATA_BIND_FORMAT_BINARY, wire, sizeof(wire),
                             NULL, &object, &error),
                  DATA_BIND_OK);

    if (object != NULL)
      attrs = data_bind_value_get(data_bind_object_value(object), "attrs");
    check_not_null(attrs);
    if (attrs != NULL) {
      check_equal(data_bind_value_count(attrs), (size_t)2u);
      first = data_bind_value_map_entry_at(attrs, 0u);
      second = data_bind_value_map_entry_at(attrs, 1u);
      check_equal(first.key, "z");
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(first.value, &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 9);
        }
      }
      check_equal(second.key, "a");
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(second.value, &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 2);
        }
      }
      check_equal(data_bind_internal_storage_kind(attrs),
                  DB_INTERNAL_STORAGE_ORDERED_MAP);
    }

    data_bind_object_free(object);
    data_bind_free(codec);
  }

  it("keeps a cloned Map ordered and owned after releasing its source") {
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindValue *source = NULL;
    DataBindValue *clone = NULL;
    const DataBindValue *attrs = NULL;
    DataBindMapEntry first = {0};
    DataBindMapEntry second = {0};

    check_equal(data_bind_create_from_text(DATA_BIND_MAP_SCHEMA,
                                           strlen(DATA_BIND_MAP_SCHEMA),
                                           &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      check_equal(data_bind_parse_json(codec, "Attributes", DATA_BIND_MAP_JSON,
                                       strlen(DATA_BIND_MAP_JSON), &source, &error),
                  DATA_BIND_OK);
    if (source != NULL)
      check_equal(data_bind_value_clone(source, &clone), DATA_BIND_OK);
    check_not_null(clone);

    data_bind_value_free(source);
    source = NULL;

    if (clone != NULL) attrs = data_bind_value_get(clone, "attrs");
    check_not_null(attrs);
    if (attrs != NULL) {
      check_equal(data_bind_internal_storage_kind(attrs),
                  DB_INTERNAL_STORAGE_ORDERED_MAP);
      first = data_bind_value_map_entry_at(attrs, 0u);
      second = data_bind_value_map_entry_at(attrs, 1u);
      check_equal(first.key, "z");
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(first.value, &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 1);
        }
      }
      check_equal(second.key, "a");
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(second.value, &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 2);
        }
      }
    }

    data_bind_value_free(clone);
    data_bind_free(codec);
  }

  it("round-trips JSON and binary maps in insertion order") {
    static const char expected_json[] = "{\"attrs\":{\"z\":1,\"a\":2}}";
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindObject *source = NULL;
    DataBindObject *roundtrip = NULL;
    char *json = NULL;
    size_t json_len = 0u;
    uint8_t *wire = NULL;
    size_t wire_len = 0u;
    const DataBindValue *attrs = NULL;
    DataBindMapEntry first = {0};
    DataBindMapEntry second = {0};

    check_equal(data_bind_create_from_text(DATA_BIND_MAP_SCHEMA,
                                           strlen(DATA_BIND_MAP_SCHEMA),
                                           &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      check_equal(data_bind_object_from(codec, "Attributes", DATA_BIND_FORMAT_JSON, DATA_BIND_MAP_JSON, strlen(DATA_BIND_MAP_JSON),
                             NULL, &source, &error),
                  DATA_BIND_OK);
    if (source != NULL)
      check_equal(data_bind_object_serialize_text(codec, source, DATA_BIND_FORMAT_JSON, &json,
                                                  &json_len, &error),
                  DATA_BIND_OK);
    check_not_null(json);
    if (json != NULL) {
      check_equal(json_len, strlen(expected_json));
      check_equal(json, expected_json);
    }
    if (source != NULL)
      check_equal(data_bind_object_serialize_bin(codec, source, &wire,
                                                 &wire_len, &error),
                  DATA_BIND_OK);
    if (wire != NULL)
      check_equal(data_bind_object_from(codec, "Attributes", DATA_BIND_FORMAT_BINARY, wire, wire_len,
                             NULL, &roundtrip, &error),
                  DATA_BIND_OK);

    if (roundtrip != NULL)
      attrs = data_bind_value_get(data_bind_object_value(roundtrip), "attrs");
    check_not_null(attrs);
    if (attrs != NULL) {
      first = data_bind_value_map_entry_at(attrs, 0u);
      second = data_bind_value_map_entry_at(attrs, 1u);
      check_equal(first.key, "z");
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(first.value, &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 1);
        }
      }
      check_equal(second.key, "a");
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(second.value, &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 2);
        }
      }
    }

    data_bind_object_free(roundtrip);
    data_bind_binary_free(wire);
    data_bind_serialized_free(json);
    data_bind_object_free(source);
    data_bind_free(codec);
  }

  it("deduplicates int32 sets in first-insertion order with ordered Set storage") {
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindValue *root = NULL;
    const DataBindValue *ids = NULL;

    check_equal(data_bind_create_from_text(DATA_BIND_SET_INT_SCHEMA,
                                           strlen(DATA_BIND_SET_INT_SCHEMA),
                                           &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      check_equal(data_bind_parse_json(codec, "NumberSet",
                                       DATA_BIND_SET_INT_DUPLICATES_JSON,
                                       strlen(DATA_BIND_SET_INT_DUPLICATES_JSON),
                                       &root, &error),
                  DATA_BIND_OK);

    check_not_null(root);
    if (root != NULL) ids = data_bind_value_get(root, "ids");
    check_not_null(ids);
    if (ids != NULL) {
      check_equal(data_bind_value_kind(ids), DATA_BIND_VALUE_SET);
      check_equal(data_bind_value_count(ids), (size_t)3u);
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(ids, 0u), &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 3);
        }
      }
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(ids, 1u), &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 1);
        }
      }
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(ids, 2u), &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 2);
        }
      }
      check_equal(data_bind_internal_storage_kind(ids),
                  DB_INTERNAL_STORAGE_ORDERED_SET);
    }

    data_bind_value_free(root);
    data_bind_free(codec);
  }

  it("deduplicates supported string sets without canonical element identity") {
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindValue *root = NULL;
    const DataBindValue *tags = NULL;

    check_equal(data_bind_create_from_text(DATA_BIND_SET_STRING_SCHEMA,
                                           strlen(DATA_BIND_SET_STRING_SCHEMA),
                                           &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      check_equal(data_bind_parse_json(codec, "StringSet",
                                       DATA_BIND_SET_STRING_DUPLICATES_JSON,
                                       strlen(DATA_BIND_SET_STRING_DUPLICATES_JSON),
                                       &root, &error),
                  DATA_BIND_OK);

    check_not_null(root);
    if (root != NULL) tags = data_bind_value_get(root, "tags");
    check_not_null(tags);
    if (tags != NULL) {
      check_equal(data_bind_value_count(tags), (size_t)2u);
      {
        const char *actual = NULL;
        DataBindStatus read_status = data_bind_value_get_string(data_bind_value_at(tags, 0u), &actual, NULL);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, "alpha");
        }
      }
      {
        const char *actual = NULL;
        DataBindStatus read_status = data_bind_value_get_string(data_bind_value_at(tags, 1u), &actual, NULL);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, "beta");
        }
      }
    }

    data_bind_value_free(root);
    data_bind_free(codec);
  }

  it("keeps a cloned Set unique and ordered after releasing its source") {
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindValue *source = NULL;
    DataBindValue *clone = NULL;
    const DataBindValue *ids = NULL;

    check_equal(data_bind_create_from_text(DATA_BIND_SET_INT_SCHEMA,
                                           strlen(DATA_BIND_SET_INT_SCHEMA),
                                           &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      check_equal(data_bind_parse_json(codec, "NumberSet",
                                       DATA_BIND_SET_INT_DUPLICATES_JSON,
                                       strlen(DATA_BIND_SET_INT_DUPLICATES_JSON),
                                       &source, &error),
                  DATA_BIND_OK);
    check_not_null(source);
    if (source != NULL)
      check_equal(data_bind_value_clone(source, &clone), DATA_BIND_OK);
    check_not_null(clone);

    data_bind_value_free(source);
    source = NULL;

    if (clone != NULL) ids = data_bind_value_get(clone, "ids");
    check_not_null(ids);
    if (ids != NULL) {
      check_equal(data_bind_internal_storage_kind(ids),
                  DB_INTERNAL_STORAGE_ORDERED_SET);
      check_equal(data_bind_value_count(ids), (size_t)3u);
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(ids, 0u), &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 3);
        }
      }
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(ids, 1u), &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 1);
        }
      }
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(ids, 2u), &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 2);
        }
      }
    }

    data_bind_value_free(clone);
    data_bind_free(codec);
  }

  it("round-trips JSON Set values in unique first-insertion order") {
    static const char expected_json[] = "{\"ids\":[3,1,2]}";
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindObject *source = NULL;
    DataBindObject *roundtrip = NULL;
    char *serialized = NULL;
    size_t serialized_len = 0u;
    const DataBindValue *ids = NULL;

    check_equal(data_bind_create_from_text(DATA_BIND_SET_INT_SCHEMA,
                                           strlen(DATA_BIND_SET_INT_SCHEMA),
                                           &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      check_equal(data_bind_object_from(codec, "NumberSet", DATA_BIND_FORMAT_JSON, DATA_BIND_SET_INT_DUPLICATES_JSON, strlen(DATA_BIND_SET_INT_DUPLICATES_JSON),
                             NULL, &source, &error),
                  DATA_BIND_OK);
    check_not_null(source);
    if (source != NULL)
      check_equal(data_bind_object_serialize_text(codec, source, DATA_BIND_FORMAT_JSON, &serialized,
                                                  &serialized_len, &error),
                  DATA_BIND_OK);
    check_not_null(serialized);
    if (serialized != NULL) {
      check_equal(serialized_len, strlen(expected_json));
      check_equal(serialized, expected_json);
      check_equal(data_bind_object_from(codec, "NumberSet", DATA_BIND_FORMAT_JSON, serialized, serialized_len,
                             NULL, &roundtrip, &error),
                  DATA_BIND_OK);
    }

    if (roundtrip != NULL)
      ids = data_bind_value_get(data_bind_object_value(roundtrip), "ids");
    check_not_null(ids);
    if (ids != NULL) {
      check_equal(data_bind_value_count(ids), (size_t)3u);
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(ids, 0u), &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 3);
        }
      }
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(ids, 1u), &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 1);
        }
      }
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(ids, 2u), &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 2);
        }
      }
    }

    data_bind_object_free(roundtrip);
    data_bind_serialized_free(serialized);
    data_bind_object_free(source);
    data_bind_free(codec);
  }

  it("round-trips binary Set values in unique first-insertion order") {
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindObject *source = NULL;
    DataBindObject *roundtrip = NULL;
    uint8_t *wire = NULL;
    size_t wire_len = 0u;
    const DataBindValue *ids = NULL;

    check_equal(data_bind_create_from_text(DATA_BIND_SET_INT_SCHEMA,
                                           strlen(DATA_BIND_SET_INT_SCHEMA),
                                           &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      check_equal(data_bind_object_from(codec, "NumberSet", DATA_BIND_FORMAT_JSON, DATA_BIND_SET_INT_DUPLICATES_JSON, strlen(DATA_BIND_SET_INT_DUPLICATES_JSON),
                             NULL, &source, &error),
                  DATA_BIND_OK);
    check_not_null(source);
    if (source != NULL)
      check_equal(data_bind_object_serialize_bin(codec, source, &wire, &wire_len,
                                                 &error),
                  DATA_BIND_OK);
    check_not_null(wire);
    if (wire != NULL)
      check_equal(data_bind_object_from(codec, "NumberSet", DATA_BIND_FORMAT_BINARY, wire, wire_len,
                             NULL, &roundtrip, &error),
                  DATA_BIND_OK);

    if (roundtrip != NULL)
      ids = data_bind_value_get(data_bind_object_value(roundtrip), "ids");
    check_not_null(ids);
    if (ids != NULL) {
      check_equal(data_bind_value_count(ids), (size_t)3u);
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(ids, 0u), &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 3);
        }
      }
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(ids, 1u), &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 1);
        }
      }
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(ids, 2u), &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 2);
        }
      }
    }

    data_bind_object_free(roundtrip);
    data_bind_binary_free(wire);
    data_bind_object_free(source);
    data_bind_free(codec);
  }

  it("marks Set value ranges as unique and ordered") {
    static const char json[] = "{\"ids\":[3,1,2]}";
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindValue *root = NULL;
    const DataBindValue *ids = NULL;
    cmeta_range range = {0};
    cmeta_range_cursor cursor = {0};
    DataBindValueRef ref = {0};

    check_equal(data_bind_create_from_text(DATA_BIND_SET_INT_SCHEMA,
                                           strlen(DATA_BIND_SET_INT_SCHEMA),
                                           &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      check_equal(data_bind_parse_json(codec, "NumberSet", json, strlen(json),
                                       &root, &error),
                  DATA_BIND_OK);
    check_not_null(root);
    if (root != NULL) ids = data_bind_value_get(root, "ids");
    check_not_null(ids);
    if (ids != NULL)
      check_equal(data_bind_cmeta_range_init(ids, DATA_BIND_CMETA_RANGE_VALUES,
                                             &range),
                  DATA_BIND_OK);

    check((range.flags & CMETA_RANGE_UNIQUE) != 0u);
    check((range.flags & CMETA_RANGE_ORDERED) != 0u);
    check_equal(cmeta_range_size(&range), (size_t)3u);
    check_equal(cmeta_range_next(&range, &cursor, &ref), CMETA_GEN_VALUE);
    {
      int32_t actual = 0;
      DataBindStatus read_status = data_bind_value_get_int32(ref.value, &actual);
      check_equal(read_status, DATA_BIND_OK);
      if (read_status == DATA_BIND_OK) {
        check_equal(actual, 3);
      }
    }
    check_equal(cmeta_range_next(&range, &cursor, &ref), CMETA_GEN_VALUE);
    {
      int32_t actual = 0;
      DataBindStatus read_status = data_bind_value_get_int32(ref.value, &actual);
      check_equal(read_status, DATA_BIND_OK);
      if (read_status == DATA_BIND_OK) {
        check_equal(actual, 1);
      }
    }
    check_equal(cmeta_range_next(&range, &cursor, &ref),
                CMETA_GEN_VALUE_AND_DONE);
    {
      int32_t actual = 0;
      DataBindStatus read_status = data_bind_value_get_int32(ref.value, &actual);
      check_equal(read_status, DATA_BIND_OK);
      if (read_status == DATA_BIND_OK) {
        check_equal(actual, 2);
      }
    }

    data_bind_value_free(root);
    data_bind_free(codec);
  }

  it("preserves ordered object fields and list values in Vec storage") {
    static const char schema[] =
        "message Ordered { int32 first; int32 second; int32 third; } "
        "message Values { list<int32> values; }";
    static const char object_json[] = "{\"first\":1,\"second\":2,\"third\":3}";
    static const char list_json[] = "{\"values\":[10,20,30]}";
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindValue *object = NULL;
    DataBindValue *holder = NULL;
    const DataBindValue *list;

    check_equal(data_bind_create_from_text(schema, strlen(schema), &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL) {
      check_equal(data_bind_parse_json(codec, "Ordered", object_json,
                                       strlen(object_json), &object, &error),
                  DATA_BIND_OK);
      check_equal(data_bind_parse_json(codec, "Values", list_json,
                                       strlen(list_json), &holder, &error),
                  DATA_BIND_OK);
    }

    check_not_null(object);
    check_not_null(holder);
    if (object != NULL) {
      check_equal(data_bind_internal_storage_kind(object), DB_INTERNAL_STORAGE_VEC);
      check_equal(data_bind_value_field_count(object), (size_t)3u);
      check_equal(data_bind_value_field_name(object, 0u), "first");
      check_equal(data_bind_value_field_name(object, 1u), "second");
      check_equal(data_bind_value_field_name(object, 2u), "third");
    }

    list = data_bind_value_get(holder, "values");
    check_not_null(list);
    if (list != NULL) {
      check_equal(data_bind_internal_storage_kind(list), DB_INTERNAL_STORAGE_VEC);
      check_equal(data_bind_value_count(list), (size_t)3u);
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(list, 0u), &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 10);
        }
      }
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(list, 1u), &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 20);
        }
      }
      {
        int32_t actual = 0;
        DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(list, 2u), &actual);
        check_equal(read_status, DATA_BIND_OK);
        if (read_status == DATA_BIND_OK) {
          check_equal(actual, 30);
        }
      }
    }

    data_bind_value_free(holder);
    data_bind_value_free(object);
    data_bind_free(codec);
  }

  it("keeps cloned object and list storage independent of the source") {
    static const char schema[] =
        "message Envelope { int32 first; int32 second; int32 third; "
        "list<int32> values; }";
    static const char json[] =
        "{\"first\":1,\"second\":2,\"third\":3,\"values\":[10,20,30]}";
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindValue *source = NULL;
    DataBindValue *clone = NULL;
    const DataBindValue *list;

    check_equal(data_bind_create_from_text(schema, strlen(schema), &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL) {
      check_equal(data_bind_parse_json(codec, "Envelope", json, strlen(json),
                                       &source, &error), DATA_BIND_OK);
    }
    check_not_null(source);
    if (source != NULL)
      check_equal(data_bind_value_clone(source, &clone), DATA_BIND_OK);
    check_not_null(clone);

    data_bind_value_free(source);
    source = NULL;

    if (clone != NULL) {
      check_equal(data_bind_internal_storage_kind(clone), DB_INTERNAL_STORAGE_VEC);
      check_equal(data_bind_value_field_name(clone, 0u), "first");
      check_equal(data_bind_value_field_name(clone, 1u), "second");
      check_equal(data_bind_value_field_name(clone, 2u), "third");
      list = data_bind_value_get(clone, "values");
      check_not_null(list);
      if (list != NULL) {
        check_equal(data_bind_internal_storage_kind(list), DB_INTERNAL_STORAGE_VEC);
        check_equal(data_bind_value_count(list), (size_t)3u);
        {
          int32_t actual = 0;
          DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(list, 0u), &actual);
          check_equal(read_status, DATA_BIND_OK);
          if (read_status == DATA_BIND_OK) {
            check_equal(actual, 10);
          }
        }
        {
          int32_t actual = 0;
          DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(list, 1u), &actual);
          check_equal(read_status, DATA_BIND_OK);
          if (read_status == DATA_BIND_OK) {
            check_equal(actual, 20);
          }
        }
        {
          int32_t actual = 0;
          DataBindStatus read_status = data_bind_value_get_int32(data_bind_value_at(list, 2u), &actual);
          check_equal(read_status, DATA_BIND_OK);
          if (read_status == DATA_BIND_OK) {
            check_equal(actual, 30);
          }
        }
      }
    }

    data_bind_value_free(clone);
    data_bind_free(codec);
  }

  it("reports retained stream Vec capacity exhaustion as a limit") {
    static const char schema[] = "message Item { int32 id; }";
    static const char json[] = "[{\"id\":1},{\"id\":2}]";
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBindStreamLimits limits = DATA_BIND_STREAM_LIMITS_INIT;
    DataBind *codec = NULL;
    DataBindValue *result = NULL;
    data_bind_stream_t *stream = NULL;

    check_equal(data_bind_create_from_text(schema, strlen(schema), &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      {
        DataBindStreamConfig config = DATA_BIND_STREAM_CONFIG_INIT;
        config.format = DATA_BIND_FORMAT_JSON;
        config.selection = DATA_BIND_STREAM_SELECT_ALL;
        config.type_name = "Item";
        config.out_value = &result;
        check_equal(data_bind_stream_create(codec, &config, &stream, &error), DATA_BIND_OK);
      }
    check_not_null(stream);
    if (stream != NULL) {
      limits.max_result_count = 1u;
      check_equal(data_bind_stream_set_limits(stream, &limits), DATA_BIND_OK);
      check_equal(data_bind_stream_feed(stream, json, strlen(json)),
                  DATA_BIND_ERR_LIMIT);
      check_equal(error.code, DATA_BIND_ERR_LIMIT);
      check_null(result);
    }

    data_bind_stream_destroy(stream);
    data_bind_value_free(result);
    data_bind_free(codec);
  }

  it("allows a retained JSON callback to cancel its stream reentrantly") {
    static const char schema[] = "message Item { int32 id; }";
    static const char json[] = "[{\"id\":1},{\"id\":2}]";
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindValue *result = NULL;
    data_bind_stream_t *stream = NULL;
    reentrant_cancel_context_t context = {0};

    check_equal(data_bind_create_from_text(schema, strlen(schema), &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      {
        DataBindStreamConfig config = DATA_BIND_STREAM_CONFIG_INIT;
        config.format = DATA_BIND_FORMAT_JSON;
        config.selection = DATA_BIND_STREAM_SELECT_ALL;
        config.type_name = "Item";
        config.out_value = &result;
        check_equal(data_bind_stream_create(codec, &config, &stream, &error), DATA_BIND_OK);
      }
    check_not_null(stream);
    if (stream != NULL) {
      context.stream = stream;
      check_equal(data_bind_stream_set_record_callback(
                      stream, cancel_stream_from_callback, &context),
                  DATA_BIND_OK);
      check_equal(data_bind_stream_feed(stream, json, strlen(json)),
                  DATA_BIND_ERR_CANCELED);
      check_equal(error.code, DATA_BIND_ERR_CANCELED);
      check_equal(context.calls, (size_t)1u);
      check_equal(context.cancel_status, DATA_BIND_ERR_CANCELED);
      check_null(result);
      check_equal(data_bind_stream_finish(stream), DATA_BIND_ERR_CANCELED);
    }

    data_bind_stream_destroy(stream);
    data_bind_value_free(result);
    data_bind_free(codec);
  }

  it("allows a retained CSV callback to cancel its stream reentrantly") {
    static const char schema[] = "message Item { int32 id; }";
    static const char csv[] = "id\n1\n2\n";
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindValue *result = NULL;
    data_bind_stream_t *stream = NULL;
    reentrant_cancel_context_t context = {0};

    check_equal(data_bind_create_from_text(schema, strlen(schema), &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      {
        DataBindStreamConfig config = DATA_BIND_STREAM_CONFIG_INIT;
        config.format = DATA_BIND_FORMAT_CSV;
        config.selection = DATA_BIND_STREAM_SELECT_ALL;
        config.type_name = "Item";
        config.out_value = &result;
        check_equal(data_bind_stream_create(codec, &config, &stream, &error), DATA_BIND_OK);
      }
    check_not_null(stream);
    if (stream != NULL) {
      context.stream = stream;
      check_equal(data_bind_stream_set_record_callback(
                      stream, cancel_stream_from_callback, &context),
                  DATA_BIND_OK);
      check_equal(data_bind_stream_feed(stream, csv, strlen(csv)),
                  DATA_BIND_ERR_CANCELED);
      check_equal(error.code, DATA_BIND_ERR_CANCELED);
      check_equal(context.calls, (size_t)1u);
      check_equal(context.cancel_status, DATA_BIND_ERR_CANCELED);
      check_null(result);
      check_equal(data_bind_stream_finish(stream), DATA_BIND_ERR_CANCELED);
    }

    data_bind_stream_destroy(stream);
    data_bind_value_free(result);
    data_bind_free(codec);
  }

  it("attaches recursive schema identities to every reachable dynamic node") {
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBindStatus create_status;
    DataBind *left_codec = NULL;
    DataBind *right_codec = NULL;
    DataBindValue *left = NULL;
    DataBindValue *right = NULL;
    const DataBindValue *child;
    const DataBindValue *children;
    const DataBindValue *tags;
    const DataBindValue *map;

    create_status = data_bind_create_from_text(DATA_BIND_RECURSIVE_IDENTITY_SCHEMA,
                                                strlen(DATA_BIND_RECURSIVE_IDENTITY_SCHEMA),
                                                &left_codec, &error);
    check_equal(create_status, DATA_BIND_OK);
    check_equal(data_bind_create_from_text(DATA_BIND_RECURSIVE_IDENTITY_SCHEMA,
                                           strlen(DATA_BIND_RECURSIVE_IDENTITY_SCHEMA),
                                           &right_codec, &error),
                DATA_BIND_OK);
    if (left_codec != NULL)
      check_equal(data_bind_parse_json(left_codec, "Envelope",
                                       DATA_BIND_RECURSIVE_IDENTITY_JSON,
                                       strlen(DATA_BIND_RECURSIVE_IDENTITY_JSON),
                                       &left, &error),
                  DATA_BIND_OK);
    if (right_codec != NULL)
      check_equal(data_bind_parse_json(right_codec, "Envelope",
                                       DATA_BIND_RECURSIVE_IDENTITY_JSON,
                                       strlen(DATA_BIND_RECURSIVE_IDENTITY_JSON),
                                       &right, &error),
                  DATA_BIND_OK);

    check(reachable_identities_are_attached(left));
    check(identities_are_semantically_equal(left, right));
    child = data_bind_value_get(left, "child");
    children = data_bind_value_get(left, "children");
    tags = data_bind_value_get(left, "tags");
    map = data_bind_value_get(left, "by_name");
    check_not_null(child);
    check_not_null(children);
    check_not_null(tags);
    check_not_null(map);
    if (left != NULL && child != NULL && children != NULL && tags != NULL && map != NULL) {
      check_false(cmeta_type_identity_equal(data_bind_value_type_identity(left),
                                            data_bind_value_type_identity(child)));
      check_false(cmeta_type_identity_equal(data_bind_value_type_identity(children),
                                            data_bind_value_type_identity(tags)));
      check_false(cmeta_type_identity_equal(data_bind_value_type_identity(tags),
                                            data_bind_value_type_identity(map)));
    }

    data_bind_value_free(right);
    data_bind_value_free(left);
    data_bind_free(right_codec);
    data_bind_free(left_codec);
  }

  it("retains nested identities for source and clone after codec destruction") {
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindValue *source = NULL;
    DataBindValue *clone = NULL;

    check_equal(data_bind_create_from_text(DATA_BIND_RECURSIVE_IDENTITY_SCHEMA,
                                           strlen(DATA_BIND_RECURSIVE_IDENTITY_SCHEMA),
                                           &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      check_equal(data_bind_parse_json(codec, "Envelope",
                                       DATA_BIND_RECURSIVE_IDENTITY_JSON,
                                       strlen(DATA_BIND_RECURSIVE_IDENTITY_JSON),
                                       &source, &error),
                  DATA_BIND_OK);
    if (source != NULL)
      check_equal(data_bind_value_clone(source, &clone), DATA_BIND_OK);
    data_bind_free(codec);
    codec = NULL;

    check(reachable_identities_are_attached(source));
    check(reachable_identities_are_attached(clone));
    check(identities_are_semantically_equal(source, clone));
    data_bind_value_free(source);
    source = NULL;
    check(reachable_identities_are_attached(clone));

    data_bind_value_free(clone);
  }

  it("attaches identities on the binary publication route") {
    static const char json[] = "{\"id\":7}";
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindObject *object = NULL;
    DataBindValue *binary_value = NULL;
    uint8_t *wire = NULL;
    size_t wire_len = 0u;

    check_equal(data_bind_create_from_text(DATA_BIND_ROUTE_SCHEMA,
                                           strlen(DATA_BIND_ROUTE_SCHEMA),
                                           &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      check_equal(data_bind_object_from(codec, "RouteItem", DATA_BIND_FORMAT_JSON, json, strlen(json),
                             NULL, &object, &error),
                  DATA_BIND_OK);
    if (object != NULL)
      check_equal(data_bind_object_serialize_bin(codec, object, &wire, &wire_len,
                                                 &error),
                  DATA_BIND_OK);
    if (wire != NULL)
      check_equal(data_bind_parse(codec, "RouteItem", wire, wire_len,
                                  &binary_value, &error),
                  DATA_BIND_OK);
    check(reachable_identities_are_attached(binary_value));

    data_bind_value_free(binary_value);
    data_bind_binary_free(wire);
    data_bind_object_free(object);
    data_bind_free(codec);
  }

  it("publishes no value at every dynamic graph allocation failure point") {
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindValue *value = NULL;
    size_t fail_after;
    int reached_success = 0;

    check_equal(data_bind_create_from_text(DATA_BIND_RECURSIVE_IDENTITY_SCHEMA,
                                           strlen(DATA_BIND_RECURSIVE_IDENTITY_SCHEMA),
                                           &codec, &error),
                DATA_BIND_OK);
    for (fail_after = 0u; codec != NULL && fail_after < 256u; ++fail_after) {
      DataBindStatus status;
      check_equal(data_bind_internal_test_set_dynamic_graph_allocation_failure(
                      fail_after),
                  DATA_BIND_OK);
      status = data_bind_parse_json(codec, "Envelope",
                                    DATA_BIND_RECURSIVE_IDENTITY_JSON,
                                    strlen(DATA_BIND_RECURSIVE_IDENTITY_JSON),
                                    &value, &error);
      if (status == DATA_BIND_OK) {
        reached_success = 1;
        break;
      }
      check_equal(status, DATA_BIND_ERR_OOM);
      check_null(value);
    }
    check_equal(data_bind_internal_test_set_dynamic_graph_allocation_failure(
                    SIZE_MAX),
                DATA_BIND_OK);
    check_true(reached_success);
    check(reachable_identities_are_attached(value));

    data_bind_value_free(value);
    data_bind_free(codec);
  }

  it("attaches identities on text direct all and path publication routes") {
    static const char json_path[] = "{\"item\":{\"id\":7},\"items\":[{\"id\":8}]}";
    static const char yaml[] = "id: 7\n";
    static const char yaml_all[] = "- id: 7\n- id: 8\n";
    static const char csv[] = "id\n7\n8\n";
    static const char xml[] = "<RouteItem><id>7</id></RouteItem>";
    static const char xml_all[] =
        "<root><RouteItem><id>7</id></RouteItem><RouteItem><id>8</id></RouteItem></root>";
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindValue *value = NULL;

    check_equal(data_bind_create_from_text(DATA_BIND_ROUTE_SCHEMA,
                                           strlen(DATA_BIND_ROUTE_SCHEMA),
                                           &codec, &error),
                DATA_BIND_OK);
#define CHECK_ROUTE(call_)                                                       \
    do {                                                                         \
      check_equal((call_), DATA_BIND_OK);                                         \
      check(reachable_identities_are_attached(value));                            \
      data_bind_value_free(value);                                                \
      value = NULL;                                                               \
    } while (0)
    CHECK_ROUTE(data_bind_parse_json_path(codec, "RouteItem", json_path,
                                          strlen(json_path), "$.item", &value,
                                          &error));
    CHECK_ROUTE(data_bind_parse_json_path_all(codec, "RouteItem", json_path,
                                              strlen(json_path), "$.items[*]",
                                              &value, &error));
    CHECK_ROUTE(data_bind_parse_yaml(codec, "RouteItem", yaml, strlen(yaml),
                                     &value, &error));
    CHECK_ROUTE(data_bind_parse_yaml_all(codec, "RouteItem", yaml_all,
                                         strlen(yaml_all), &value, &error));
    CHECK_ROUTE(data_bind_parse_yaml_path(codec, "RouteItem", "item:\n  id: 7\n",
                                          strlen("item:\n  id: 7\n"), "/item",
                                          &value, &error));
    CHECK_ROUTE(data_bind_parse_csv(codec, "RouteItem", csv, strlen(csv), 0u,
                                    &value, &error));
    CHECK_ROUTE(data_bind_parse_csv_all(codec, "RouteItem", csv, strlen(csv),
                                        &value, &error));
    CHECK_ROUTE(data_bind_parse_csv_path(codec, "RouteItem", csv, strlen(csv),
                                         "id >= 8", &value, &error));
    CHECK_ROUTE(data_bind_parse_xml(codec, "RouteItem", xml, strlen(xml),
                                    &value, &error));
    CHECK_ROUTE(data_bind_parse_xml_path_all(codec, "RouteItem", xml_all,
                                             strlen(xml_all), "//RouteItem",
                                             &value, &error));
#undef CHECK_ROUTE
    data_bind_free(codec);
  }

  it("attaches identities before retained stream and callback publication") {
    static const char json[] = "[{\"id\":7},{\"id\":8}]";
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindValue *result = NULL;
    data_bind_stream_t *stream = NULL;
    identity_callback_context_t context = {0u, 1};

    check_equal(data_bind_create_from_text(DATA_BIND_ROUTE_SCHEMA,
                                           strlen(DATA_BIND_ROUTE_SCHEMA),
                                           &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      {
        DataBindStreamConfig config = DATA_BIND_STREAM_CONFIG_INIT;
        config.format = DATA_BIND_FORMAT_JSON;
        config.selection = DATA_BIND_STREAM_SELECT_ALL;
        config.type_name = "RouteItem";
        config.out_value = &result;
        check_equal(data_bind_stream_create(codec, &config, &stream, &error), DATA_BIND_OK);
      }
    check_not_null(stream);
    if (stream != NULL) {
      check_equal(data_bind_stream_set_record_callback(stream,
                                                       inspect_stream_identity,
                                                       &context),
                  DATA_BIND_OK);
      check_equal(data_bind_stream_feed(stream, json, strlen(json)), DATA_BIND_OK);
      check_equal(data_bind_stream_finish(stream), DATA_BIND_OK);
    }
    check_equal(context.calls, (size_t)2u);
    check_true(context.all_attached);
    check(reachable_identities_are_attached(result));

    data_bind_stream_destroy(stream);
    data_bind_value_free(result);
    data_bind_free(codec);
  }

  it("assigns retained JSON and XML stream items despite nested sequences") {
    static const char json[] = "[{\"id\":7,\"values\":[11]}]";
    static const char xml[] =
        "<root><StreamItem><id>7</id><values>11</values></StreamItem></root>";
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindValue *result = NULL;
    data_bind_stream_t *stream = NULL;

    check_equal(data_bind_create_from_text(DATA_BIND_STREAM_IDENTITY_SCHEMA,
                                           strlen(DATA_BIND_STREAM_IDENTITY_SCHEMA),
                                           &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      {
        DataBindStreamConfig config = DATA_BIND_STREAM_CONFIG_INIT;
        config.format = DATA_BIND_FORMAT_JSON;
        config.selection = DATA_BIND_STREAM_SELECT_ALL;
        config.type_name = "StreamItem";
        config.out_value = &result;
        check_equal(data_bind_stream_create(codec, &config, &stream, &error), DATA_BIND_OK);
      }
    check_not_null(stream);
    if (stream != NULL) {
      check_equal(data_bind_stream_feed(stream, json, strlen(json)), DATA_BIND_OK);
      check_equal(data_bind_stream_finish(stream), DATA_BIND_OK);
      check(reachable_identities_are_attached(result));
    }
    data_bind_stream_destroy(stream);
    data_bind_value_free(result);
    result = NULL;
    stream = NULL;

    if (codec != NULL)
      {
        DataBindStreamConfig config = DATA_BIND_STREAM_CONFIG_INIT;
        config.format = DATA_BIND_FORMAT_XML;
        config.selection = DATA_BIND_STREAM_SELECT_PATH_ALL;
        config.type_name = "StreamItem";
        config.path = "//StreamItem";
        config.out_value = &result;
        check_equal(data_bind_stream_create(codec, &config, &stream, &error), DATA_BIND_OK);
      }
    check_not_null(stream);
    if (stream != NULL) {
      check_equal(data_bind_stream_feed(stream, xml, strlen(xml)), DATA_BIND_OK);
      check_equal(data_bind_stream_finish(stream), DATA_BIND_OK);
      check(reachable_identities_are_attached(result));
    }

    data_bind_stream_destroy(stream);
    data_bind_value_free(result);
    data_bind_free(codec);
  }

  it("keeps CSV stream clone identities after releasing its source") {
    static const char csv[] = "id,values[0]\n7,11\n";
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBind *codec = NULL;
    DataBindValue *source = NULL;
    DataBindValue *clone = NULL;
    DataBindValue *fresh = NULL;
    DataBindValue *callback_result = NULL;
    data_bind_stream_t *stream = NULL;
    identity_callback_context_t callback_context = {0u, 1};

    check_equal(data_bind_create_from_text(DATA_BIND_STREAM_IDENTITY_SCHEMA,
                                           strlen(DATA_BIND_STREAM_IDENTITY_SCHEMA),
                                           &codec, &error),
                DATA_BIND_OK);
    if (codec != NULL)
      {
        DataBindStreamConfig config = DATA_BIND_STREAM_CONFIG_INIT;
        config.format = DATA_BIND_FORMAT_CSV;
        config.selection = DATA_BIND_STREAM_SELECT_ALL;
        config.type_name = "StreamItem";
        config.out_value = &source;
        check_equal(data_bind_stream_create(codec, &config, &stream, &error), DATA_BIND_OK);
      }
    check_not_null(stream);
    if (stream != NULL) {
      check_equal(data_bind_stream_feed(stream, csv, strlen(csv)), DATA_BIND_OK);
      check_equal(data_bind_stream_finish(stream), DATA_BIND_OK);
    }
    if (source != NULL)
      check_equal(data_bind_value_clone(source, &clone), DATA_BIND_OK);
    check_not_null(clone);
    data_bind_stream_destroy(stream);
    stream = NULL;
    data_bind_value_free(source);
    source = NULL;

    check(reachable_identities_are_attached(clone));
    if (codec != NULL)
      check_equal(data_bind_parse_csv_all(codec, "StreamItem", csv, strlen(csv),
                                          &fresh, &error), DATA_BIND_OK);
    check(identities_are_semantically_equal(clone, fresh));

    if (codec != NULL)
      {
        DataBindStreamConfig config = DATA_BIND_STREAM_CONFIG_INIT;
        config.format = DATA_BIND_FORMAT_CSV;
        config.selection = DATA_BIND_STREAM_SELECT_ALL;
        config.type_name = "StreamItem";
        config.out_value = &callback_result;
        check_equal(data_bind_stream_create(codec, &config, &stream, &error), DATA_BIND_OK);
      }
    check_not_null(stream);
    if (stream != NULL) {
      check_equal(data_bind_stream_set_record_callback(stream, inspect_stream_identity,
                                                       &callback_context), DATA_BIND_OK);
      check_equal(data_bind_stream_set_output_mode(stream,
                                                    DATA_BIND_STREAM_OUTPUT_CALLBACK_ONLY),
                  DATA_BIND_OK);
      check_equal(data_bind_stream_feed(stream, csv, strlen(csv)), DATA_BIND_OK);
      check_equal(data_bind_stream_finish(stream), DATA_BIND_OK);
    }
    check_equal(callback_context.calls, (size_t)1u);
    check_true(callback_context.all_attached);

    data_bind_stream_destroy(stream);
    data_bind_value_free(callback_result);
    data_bind_value_free(fresh);
    data_bind_value_free(clone);
    data_bind_free(codec);
  }
}
