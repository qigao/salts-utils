#include "data_bind.h"
#include "tinytest.h"

static const DataBindObjectOptions record_options = {
    sizeof(DataBindObjectOptions), DATA_BIND_OBJECT_REQUIRE_RECORD, 0u};

#include <string.h>

spec("data_bind record API") {
  it("preserves collection order and format-specific collection shapes") {
    static const char schema[] =
        "message Collections { list<uint32> values; set<string> tags; "
        "map<string,int32> attrs; }";
    static const char input[] =
        "{\"values\":[3,1,3],\"tags\":[\"z\",\"a\",\"z\"],"
        "\"attrs\":{\"z\":9,\"a\":2}}";
    static const char expected[] =
        "{\"values\":[3,1,3],\"tags\":[\"z\",\"a\"],\"attrs\":{\"z\":9,\"a\":2}}";
    DataBind *codec = NULL;
    DataBindObject *record = NULL;
    DataBindObject *decoded = NULL;
    DataBindError error = DATA_BIND_ERROR_INIT;
    char *text = NULL;
    size_t text_len = 0;

    check_equal(data_bind_create_from_text(schema, sizeof(schema) - 1, &codec, &error),
                DATA_BIND_OK);
    if (codec == NULL) return;
    check_equal(data_bind_object_from(codec, "Collections", DATA_BIND_FORMAT_JSON, input, sizeof(input) - 1,
                             &record_options, &record, &error), DATA_BIND_OK);
    if (record == NULL) {
      data_bind_free(codec);
      return;
    }

    check_equal(data_bind_object_serialize_text(codec, record, DATA_BIND_FORMAT_XML, &text, &text_len, &error),
                DATA_BIND_OK);
    check_contains(text, "<values>3</values><values>1</values><values>3</values>");
    check_contains(text, "<tags>z</tags><tags>a</tags>");
    check_contains(text, "<attrs><z>9</z><a>2</a></attrs>");
    data_bind_serialized_free(text);
    text = NULL;

    check_equal(data_bind_object_serialize_text(codec, record, DATA_BIND_FORMAT_CSV, &text, &text_len, &error),
                DATA_BIND_OK);
    check_equal(text,
                "values[0],values[1],values[2],tags[0],tags[1],attrs.z,attrs.a\r\n"
                "3,1,3,z,a,9,2\r\n");
    data_bind_serialized_free(text);
    text = NULL;

    check_equal(data_bind_object_serialize_text(codec, record, DATA_BIND_FORMAT_YAML, &text, &text_len, &error),
                DATA_BIND_OK);
    if (text != NULL) {
      check_equal(data_bind_object_from(codec, "Collections", DATA_BIND_FORMAT_YAML, text, text_len,
                             &record_options, &decoded, &error), DATA_BIND_OK);
    }
    data_bind_serialized_free(text);
    text = NULL;
    check_not_null(decoded);
    check_equal(data_bind_object_serialize_text(codec, decoded, DATA_BIND_FORMAT_JSON, &text, &text_len, &error),
                DATA_BIND_OK);
    check_equal(text, expected);
    data_bind_serialized_free(text);
    text = NULL;

    check_equal(data_bind_object_serialize_text(codec, record, DATA_BIND_FORMAT_JSON, &text, &text_len, &error),
                DATA_BIND_OK);
    check_equal(text, expected);
    data_bind_serialized_free(text);
    data_bind_object_free(decoded);
    data_bind_object_free(record);
    data_bind_free(codec);
  }

  it("reads native text formats and pure C binary records") {
    static const char schema[] = "message Order { uint32 id; string symbol; }";
    static const char json[] = "{\"id\":7,\"symbol\":\"JSON\"}";
    static const char yaml[] = "id: 8\nsymbol: YAML\n";
    static const char xml[] = "<order><id>9</id><symbol>XML</symbol></order>";
    static const char csv[] = "id,symbol\n10,CSV\n";
    DataBind *codec = NULL;
    DataBindObject *record = NULL;
    DataBindObject *decoded = NULL;
    DataBindRecordField id_field = DATA_BIND_RECORD_FIELD_INIT;
    DataBindStringView symbol = DATA_BIND_STRING_VIEW_INIT;
    DataBindError error = DATA_BIND_ERROR_INIT;
    uint8_t *wire = NULL;
    size_t wire_len = 0;
    uint32_t id = 0;
    char *text = NULL;
    size_t text_len = 0;

    check_equal(data_bind_create_from_text(schema, sizeof(schema) - 1, &codec, &error),
                 DATA_BIND_OK);
    check_not_null(codec);
    if (codec == NULL) return;

    check_equal(
        data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_JSON, json, sizeof(json) - 1,
                             &record_options, &record, &error),
        DATA_BIND_OK);
    check_not_null(record);
    check_equal(data_bind_object_type_name(record), "Order");
    check_equal(data_bind_record_get_u32(record, "id", &id, &error), DATA_BIND_OK);
    check_equal(id, 7);
    check_equal(data_bind_record_get_string(record, "symbol", &symbol, &error), DATA_BIND_OK);
    check_equal(symbol.length, 4);
    check_equal(symbol.data, "JSON", 4);

    check_equal(data_bind_record_find_field(record, "id", &id_field, &error), DATA_BIND_OK);
    id = 0;
    check_equal(data_bind_record_field_get_u32(&id_field, &id, &error), DATA_BIND_OK);
    check_equal(id, 7);

    check_equal(data_bind_object_serialize_text(codec, record, DATA_BIND_FORMAT_JSON, &text, &text_len, &error),
                 DATA_BIND_OK);
    check_contains(text, "\"id\":7");
    data_bind_serialized_free(text);
    text = NULL;
    check_equal(data_bind_object_serialize_text(codec, record, DATA_BIND_FORMAT_YAML, &text, &text_len, &error),
                 DATA_BIND_OK);
    check_contains(text, "\"id\": 7");
    data_bind_serialized_free(text);
    text = NULL;
    check_equal(data_bind_object_serialize_text(codec, record, DATA_BIND_FORMAT_XML, &text, &text_len, &error),
                 DATA_BIND_OK);
    check_contains(text, "<id>7</id>");
    data_bind_serialized_free(text);
    text = NULL;
    check_equal(data_bind_object_serialize_text(codec, record, DATA_BIND_FORMAT_CSV, &text, &text_len, &error),
                 DATA_BIND_OK);
    check_contains(text, "id,symbol");
    check_contains(text, "7,JSON");
    data_bind_serialized_free(text);
    text = NULL;

    check_equal(data_bind_object_serialize_bin(codec, record, &wire, &wire_len, &error),
                 DATA_BIND_OK);
    check_not_null(wire);
    check_greater(wire_len, 0);
    if (wire != NULL) {
      check_equal(data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_BINARY, wire, wire_len,
                             &record_options, &decoded, &error),
                   DATA_BIND_OK);
      check_equal(data_bind_record_get_u32(decoded, "id", &id, &error), DATA_BIND_OK);
      check_equal(id, 7);
    }
    data_bind_object_free(decoded);
    decoded = NULL;
    data_bind_binary_free(wire);
    wire = NULL;
    data_bind_object_free(record);
    record = NULL;

    check_equal(
        data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_YAML, yaml, sizeof(yaml) - 1,
                             &record_options, &record, &error),
        DATA_BIND_OK);
    check_equal(data_bind_record_get_u32(record, "id", &id, &error), DATA_BIND_OK);
    check_equal(id, 8);
    data_bind_object_free(record);
    record = NULL;

    check_equal(data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_XML, xml, sizeof(xml) - 1,
                             &record_options, &record, &error),
                 DATA_BIND_OK);
    check_equal(data_bind_record_get_u32(record, "id", &id, &error), DATA_BIND_OK);
    check_equal(id, 9);
    data_bind_object_free(record);
    record = NULL;

    check_equal(
        data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_CSV, csv, sizeof(csv) - 1,
                             &(DataBindObjectOptions){sizeof(DataBindObjectOptions), DATA_BIND_OBJECT_REQUIRE_RECORD, 0}, &record, &error),
        DATA_BIND_OK);
    check_equal(data_bind_record_get_u32(record, "id", &id, &error), DATA_BIND_OK);
    check_equal(id, 10);
    data_bind_object_free(record);
    data_bind_free(codec);
  }

  it("traverses nested objects lists maps and borrowed data") {
    static const char schema[] =
        "composite Header { uint32 seq; }"
        "group Fill { int32 price; uint32 qty; }"
        "message Order { Header header; group<Fill> fills; map<string,uint32> attrs; "
        "bytes payload; }";
    static const char json[] = "{\"header\":{\"seq\":3},\"fills\":[{\"price\":100,\"qty\":2}],"
                               "\"attrs\":{\"desk\":7},\"payload\":\"raw\"}";
    DataBind *codec = NULL;
    DataBindObject *record = NULL;
    DataBindRecordView header = DATA_BIND_RECORD_VIEW_INIT;
    DataBindRecordView fill = DATA_BIND_RECORD_VIEW_INIT;
    DataBindListView fills = DATA_BIND_LIST_VIEW_INIT;
    DataBindRecordMapView attrs = DATA_BIND_RECORD_MAP_VIEW_INIT;
    DataBindBytesView payload = DATA_BIND_BYTES_VIEW_INIT;
    DataBindStringView key = DATA_BIND_STRING_VIEW_INIT;
    DataBindRecordField field = DATA_BIND_RECORD_FIELD_INIT;
    DataBindRecordField item = DATA_BIND_RECORD_FIELD_INIT;
    DataBindError error = DATA_BIND_ERROR_INIT;
    uint32_t value = 0;
    int32_t price = 0;

    check_equal(data_bind_create_from_text(schema, sizeof(schema) - 1, &codec, &error),
                 DATA_BIND_OK);
    check_not_null(codec);
    if (codec == NULL) return;
    check_equal(
        data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_JSON, json, sizeof(json) - 1,
                             &record_options, &record, &error),
        DATA_BIND_OK);
    check_not_null(record);
    if (record == NULL) {
      data_bind_free(codec);
      return;
    }

    check_equal(data_bind_record_get_object(record, "header", &header, &error), DATA_BIND_OK);
    check_equal(data_bind_record_view_find_field(&header, "seq", &field, &error), DATA_BIND_OK);
    check_equal(data_bind_record_field_get_u32(&field, &value, &error), DATA_BIND_OK);
    check_equal(value, 3);

    check_equal(data_bind_record_get_list(record, "fills", &fills, &error), DATA_BIND_OK);
    check_equal(data_bind_list_view_count(&fills), 1);
    check_equal(data_bind_list_view_at(&fills, 0, &item, &error), DATA_BIND_OK);
    check_equal(data_bind_record_field_get_object(&item, &fill, &error), DATA_BIND_OK);
    field = (DataBindRecordField)DATA_BIND_RECORD_FIELD_INIT;
    check_equal(data_bind_record_view_find_field(&fill, "price", &field, &error), DATA_BIND_OK);
    check_equal(data_bind_record_field_get_i32(&field, &price, &error), DATA_BIND_OK);
    check_equal(price, 100);

    check_equal(data_bind_record_get_map(record, "attrs", &attrs, &error), DATA_BIND_OK);
    check_equal(data_bind_record_map_view_count(&attrs), 1);
    item = (DataBindRecordField)DATA_BIND_RECORD_FIELD_INIT;
    check_equal(data_bind_record_map_view_at(&attrs, 0, &key, &item, &error), DATA_BIND_OK);
    check_equal(key.length, 4);
    check_equal(key.data, "desk", 4);
    check_equal(data_bind_record_field_get_u32(&item, &value, &error), DATA_BIND_OK);
    check_equal(value, 7);

    check_equal(data_bind_record_get_bytes(record, "payload", &payload, &error), DATA_BIND_OK);
    check_equal(payload.length, 3);
    check_equal(payload.data, "raw", 3);

    data_bind_object_free(record);
    data_bind_free(codec);
  }

  it("uses the pure C binary parser for records and dynamic values") {
    static const char schema[] =
        "composite Header { uint32 seq; }"
        "group Fill { int32 price; uint32 qty; }"
        "message Order { Header header; group<Fill> fills; string symbol; }";
    static const char json[] =
        "{\"header\":{\"seq\":3},\"fills\":[{\"price\":100,\"qty\":2},"
        "{\"price\":101,\"qty\":4}],\"symbol\":\"XYZ\"}";
    DataBind *codec = NULL;
    DataBindObject *source = NULL;
    DataBindObject *decoded = NULL;
    DataBindObject *failed = NULL;
    DataBindValue *dynamic = NULL;
    DataBindRecordView header = DATA_BIND_RECORD_VIEW_INIT;
    DataBindRecordView fill = DATA_BIND_RECORD_VIEW_INIT;
    DataBindListView fills = DATA_BIND_LIST_VIEW_INIT;
    DataBindRecordField field = DATA_BIND_RECORD_FIELD_INIT;
    DataBindRecordField item = DATA_BIND_RECORD_FIELD_INIT;
    DataBindError error = DATA_BIND_ERROR_INIT;
    uint8_t *wire = NULL;
    size_t wire_len = 0;
    char *roundtrip_json = NULL;
    size_t roundtrip_json_len = 0;
    uint32_t u32 = 0;
    int32_t i32 = 0;

    check_equal(data_bind_create_from_text(schema, sizeof(schema) - 1, &codec, &error),
                 DATA_BIND_OK);
    check_equal(
        data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_JSON, json, sizeof(json) - 1,
                             &record_options, &source, &error),
        DATA_BIND_OK);
    check_equal(data_bind_object_serialize_bin(codec, source, &wire, &wire_len, &error),
                 DATA_BIND_OK);
    check_greater(wire_len, 1);

    check_equal(data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_BINARY, wire, wire_len,
                             &record_options, &decoded, &error),
                 DATA_BIND_OK);
    check_equal(data_bind_record_get_object(decoded, "header", &header, &error), DATA_BIND_OK);
    check_equal(data_bind_record_view_find_field(&header, "seq", &field, &error), DATA_BIND_OK);
    check_equal(data_bind_record_field_get_u32(&field, &u32, &error), DATA_BIND_OK);
    check_equal(u32, 3);
    check_equal(data_bind_record_get_list(decoded, "fills", &fills, &error), DATA_BIND_OK);
    check_equal(data_bind_list_view_count(&fills), 2);
    check_equal(data_bind_list_view_at(&fills, 1, &item, &error), DATA_BIND_OK);
    check_equal(data_bind_record_field_get_object(&item, &fill, &error), DATA_BIND_OK);
    field = (DataBindRecordField)DATA_BIND_RECORD_FIELD_INIT;
    check_equal(data_bind_record_view_find_field(&fill, "price", &field, &error), DATA_BIND_OK);
    check_equal(data_bind_record_field_get_i32(&field, &i32, &error), DATA_BIND_OK);
    check_equal(i32, 101);
    check_equal(data_bind_object_serialize_text(codec, decoded, DATA_BIND_FORMAT_JSON, &roundtrip_json,
                                                 &roundtrip_json_len, &error),
                 DATA_BIND_OK);
    check_contains(roundtrip_json, "\"header\":{\"seq\":3}");
    check_contains(roundtrip_json, "\"fills\":[{\"price\":100,\"qty\":2}");

    check_equal(data_bind_parse(codec, "Order", wire, wire_len, &dynamic, &error), DATA_BIND_OK);
    check_not_null(data_bind_value_get(data_bind_value_get(dynamic, "header"), "seq"));

    check_equal(data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_BINARY, wire, wire_len - 1,
                             &record_options, &failed, &error),
                 DATA_BIND_ERR_PARSE);
    check_null(failed);

    data_bind_free(codec);
    codec = NULL;
    header = (DataBindRecordView)DATA_BIND_RECORD_VIEW_INIT;
    field = (DataBindRecordField)DATA_BIND_RECORD_FIELD_INIT;
    check_equal(data_bind_record_get_object(decoded, "header", &header, &error), DATA_BIND_OK);
    check_equal(data_bind_record_view_find_field(&header, "seq", &field, &error), DATA_BIND_OK);
    check_equal(data_bind_record_field_get_u32(&field, &u32, &error), DATA_BIND_OK);
    check_equal(u32, 3);

    data_bind_value_free(dynamic);
    data_bind_serialized_free(roundtrip_json);
    data_bind_object_free(decoded);
    data_bind_binary_free(wire);
    data_bind_object_free(source);
  }

  it("fails strictly for missing fields type mismatches and invalid handles") {
    static const char schema[] = "message Order { uint32 id; string symbol; }";
    static const char json[] = "{\"id\":7,\"symbol\":\"ABC\"}";
    DataBind *codec = NULL;
    DataBindObject *record = NULL;
    DataBindRecordField field = DATA_BIND_RECORD_FIELD_INIT;
    DataBindError error = DATA_BIND_ERROR_INIT;
    uint32_t id = 99;

    check_equal(data_bind_create_from_text(schema, sizeof(schema) - 1, &codec, &error),
                 DATA_BIND_OK);
    check_equal(
        data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_JSON, json, sizeof(json) - 1,
                             &record_options, &record, &error),
        DATA_BIND_OK);

    check_equal(data_bind_record_get_u32(record, "missing", &id, &error),
                 DATA_BIND_ERR_TYPE_MISMATCH);
    check_equal(id, 99);
    check_equal(error.path, "missing");

    check_equal(data_bind_record_get_u32(record, "symbol", &id, &error),
                 DATA_BIND_ERR_TYPE_MISMATCH);
    check_equal(id, 99);
    check_equal(error.path, "symbol");

    field.size = 0;
    check_equal(data_bind_record_find_field(record, "id", &field, &error),
                 DATA_BIND_ERR_INVALID_ARG);

    data_bind_object_free(record);
    data_bind_free(codec);
  }

  it("rejects scalar roots while preserving the owning object API") {
    static const char schema[] = "enum Side <uint8> { Buy = 1; Sell = 2; }";
    static const char json[] = "\"Buy\"";
    DataBind *codec = NULL;
    DataBindObject *object = NULL;
    DataBindObject *record = NULL;
    DataBindError error = DATA_BIND_ERROR_INIT;

    check_equal(data_bind_create_from_text(schema, sizeof(schema) - 1, &codec, &error),
                 DATA_BIND_OK);
    check_equal(data_bind_object_from(codec, "Side", DATA_BIND_FORMAT_JSON, json, sizeof(json) - 1,
                             NULL, &object, &error),
                 DATA_BIND_OK);
    check_equal(data_bind_value_kind(data_bind_object_value(object)), DATA_BIND_VALUE_INT);

    check_equal(data_bind_object_from(codec, "Side", DATA_BIND_FORMAT_JSON, json, sizeof(json) - 1,
                             &record_options, &record, &error),
                 DATA_BIND_ERR_TYPE_MISMATCH);
    check_null(record);
    check_equal(error.path, "Side");

    data_bind_object_free(object);
    data_bind_free(codec);
  }
}
