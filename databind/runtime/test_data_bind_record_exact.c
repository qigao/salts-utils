#include "data_bind.h"
#include "tinytest.h"

static const DataBindObjectOptions record_options = {
    sizeof(DataBindObjectOptions), DATA_BIND_OBJECT_REQUIRE_RECORD, 0u};

spec("DataBind exact JSON record binding") {
  it("keeps legacy coercion while exact mode rejects token and field drift") {
    static const char schema[] =
        "message Order { uint32 id; string symbol; }";
    static const char valid[] =
        "{\"id\":7,\"symbol\":\"inspect\"}";
    static const char number_as_string[] =
        "{\"id\":7,\"symbol\":9}";
    static const char string_as_number[] =
        "{\"id\":\"7\",\"symbol\":\"inspect\"}";
    static const char unknown_field[] =
        "{\"id\":7,\"symbol\":\"inspect\",\"backend\":\"forbidden\"}";
    DataBindObjectOptions exact = DATA_BIND_OBJECT_OPTIONS_INIT;
    DataBind *codec = NULL;
    DataBindObject *record = NULL;
    DataBindError error = DATA_BIND_ERROR_INIT;

    exact.flags = DATA_BIND_OBJECT_REQUIRE_RECORD |
                  DATA_BIND_OBJECT_JSON_EXACT_SCALAR_TOKENS |
                  DATA_BIND_OBJECT_JSON_REJECT_UNKNOWN_FIELDS;

    check_equal(data_bind_create_from_text(schema, sizeof(schema) - 1u,
                                           &codec, &error),
                DATA_BIND_OK);
    check_not_null(codec);
    if (codec == NULL) return;

    /* Historical dynamic binding remains permissive. */
    check_equal(data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_JSON, number_as_string, sizeof(number_as_string) - 1u,
                             &record_options, &record, &error),
                DATA_BIND_OK);
    check_not_null(record);
    check_not_null(data_bind_value_type_identity(data_bind_object_value(record)));
    data_bind_object_free(record);
    record = NULL;

    check_equal(data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_JSON, valid, sizeof(valid) - 1u,
                             &exact, &record, &error),
                DATA_BIND_OK);
    check_not_null(record);
    check_not_null(data_bind_value_type_identity(data_bind_object_value(record)));
    data_bind_object_free(record);
    record = NULL;

    check_equal(data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_JSON, number_as_string, sizeof(number_as_string) - 1u,
                             &exact, &record, &error),
                DATA_BIND_ERR_TYPE_MISMATCH);
    check_null(record);

    check_equal(data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_JSON, string_as_number, sizeof(string_as_number) - 1u,
                             &exact, &record, &error),
                DATA_BIND_ERR_TYPE_MISMATCH);
    check_null(record);

    check_equal(data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_JSON, unknown_field, sizeof(unknown_field) - 1u,
                             &exact, &record, &error),
                DATA_BIND_ERR_TYPE_MISMATCH);
    check_null(record);

    exact.flags = UINT32_C(1) << 31;
    check_equal(data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_JSON, valid, sizeof(valid) - 1u,
                             &exact, &record, &error),
                DATA_BIND_ERR_INVALID_ARG);
    check_null(record);

    exact = (DataBindObjectOptions)DATA_BIND_OBJECT_OPTIONS_INIT;
    exact.flags = DATA_BIND_OBJECT_JSON_EXACT_SCALAR_TOKENS;
    check_equal(data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_YAML,
                    valid, sizeof(valid) - 1u, &exact, &record, &error),
                DATA_BIND_ERR_INVALID_ARG);
    check_null(record);
    exact.flags = 0u;
    exact.csv_row = 1u;
    check_equal(data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_JSON,
                    valid, sizeof(valid) - 1u, &exact, &record, &error),
                DATA_BIND_ERR_INVALID_ARG);
    check_null(record);
    exact.csv_row = 0u;
    exact.size = sizeof(size_t);
    check_equal(data_bind_object_from(codec, "Order", DATA_BIND_FORMAT_JSON,
                    valid, sizeof(valid) - 1u, &exact, &record, &error),
                DATA_BIND_ERR_INVALID_ARG);
    check_null(record);

    data_bind_free(codec);
  }
}
