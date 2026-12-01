#include "data_bind_binding_plan.h"
#include "data_bind_message_plan_internal.h"
#include "data_bind_native_internal.h"

#include <cmeta/type_traits.h>

#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct DataBindBindingPlanEntryOwned {
  DataBindBindingPlanEntry view;
  const DataBindNativePlan *native_plan; /* borrowed from owning MessagePlan */
  char *space;
  char *name;
  char *schema_field;
  char *function_param;
  char *default_value;
  char *format;
} DataBindBindingPlanEntryOwned;

struct DataBindBindingPlan {
  char *operation_id;
  char *projection_id;
  const cmeta_function_desc *function;
  const DataBindNativeTypeBinding *request;
  const DataBindNativeTypeBinding *response;

  DataBindBindingPlanEntryOwned *ingress;
  size_t ingress_count;
  DataBindMessagePlan *request_message;
  DataBindBindingPlanEntryOwned *egress;
  size_t egress_count;
  DataBindMessagePlan *response_message;

  DataBindBindingPlanEntryOwned *errors;
  DataBindNativeTypeBinding *error_native_bindings;
  DataBindMessagePlan **error_messages;
  size_t error_count;
  size_t error_param_index;
  size_t error_envelope_bytes;
  size_t error_kind_offset;
  size_t error_kind_bytes;
  int has_error_param;

  const cmeta_data_desc **param_data;
  unsigned char *param_ingress;
  unsigned char *param_egress;
  size_t param_count;

  size_t request_root_param;
  int has_request_root_param;
  size_t response_root_param;
  int has_response_root_param;
  int response_uses_return;
};

static size_t plan_out_size(size_t requested, size_t full_size) {
  return requested != 0u && requested < full_size ? requested : full_size;
}

static void service_native_error_clear(DataBindError *error) {
  size_t size;
  if (error == NULL) return;
  size = plan_out_size(error->size, sizeof(*error));
  memset(error, 0, size);
  if (size >= sizeof(size_t)) error->size = size;
  if (size >= offsetof(DataBindError, code) + sizeof(error->code))
    error->code = DATA_BIND_OK;
  if (size >= offsetof(DataBindError, line) + sizeof(error->line))
    error->line = -1;
  if (size >= offsetof(DataBindError, column) + sizeof(error->column))
    error->column = -1;
}

static DataBindStatus service_native_error_fail(
    DataBindError *error, DataBindStatus status,
    const char *path, const char *fmt, ...) {
  va_list ap;
  size_t size;

  if (error == NULL) return status;
  size = plan_out_size(error->size, sizeof(*error));
  service_native_error_clear(error);
  if (size >= offsetof(DataBindError, code) + sizeof(error->code))
    error->code = status;
  if (path != NULL &&
      size >= offsetof(DataBindError, path) + sizeof(error->path))
    snprintf(error->path, sizeof(error->path), "%s", path);
  if (fmt != NULL &&
      size >= offsetof(DataBindError, message) + sizeof(error->message)) {
    va_start(ap, fmt);
    vsnprintf(error->message, sizeof(error->message), fmt, ap);
    va_end(ap);
  }
  return status;
}

DataBindStatus data_bind_service_native_error_restore_zero(
    const DataBindServiceNativeBinding *binding,
    void *error_envelope,
    size_t error_envelope_bytes,
    DataBindError *error) {
  unsigned char *base = (unsigned char *)error_envelope;
  const DataBindNativeErrorBinding *active = NULL;
  const cmeta_data_desc *active_data = NULL;
  uint32_t kind = 0u;
  size_t i;

  service_native_error_clear(error);
  if (binding == NULL)
    return service_native_error_fail(
        error, DATA_BIND_ERR_INVALID_ARG, NULL,
        "Service native binding is required");

  if (binding->size < sizeof(*binding) ||
      binding->abi_version != DATA_BIND_BINDING_PLAN_ABI_VERSION)
    return service_native_error_fail(
        error, DATA_BIND_ERR_SCHEMA, NULL,
        "Service native binding ABI is invalid");

  if (binding->error_count == 0u) {
    if (binding->errors != NULL ||
        binding->error_param_index != SIZE_MAX ||
        binding->error_envelope_bytes != 0u ||
        binding->error_kind_offset != 0u ||
        binding->error_kind_bytes != 0u)
      return service_native_error_fail(
          error, DATA_BIND_ERR_SCHEMA, NULL,
          "Non-throws Service published typed-error envelope metadata");
    return DATA_BIND_OK;
  }

  if (binding->errors == NULL ||
      binding->error_count > UINT32_MAX ||
      binding->error_envelope_bytes == 0u ||
      binding->error_kind_bytes != sizeof(uint32_t) ||
      binding->error_kind_offset > binding->error_envelope_bytes ||
      binding->error_envelope_bytes - binding->error_kind_offset <
          binding->error_kind_bytes)
    return service_native_error_fail(
        error, DATA_BIND_ERR_SCHEMA, NULL,
        "Typed-error Service native envelope metadata is incomplete");

  if (base == NULL)
    return service_native_error_fail(
        error, DATA_BIND_ERR_INVALID_ARG, NULL,
        "Typed-error envelope storage is required");
  if (error_envelope_bytes < binding->error_envelope_bytes)
    return service_native_error_fail(
        error, DATA_BIND_ERR_BUFFER_TOO_SMALL, NULL,
        "Typed-error envelope storage is smaller than the generated ABI");

  /*
   * Validate the generated kind table before inspecting caller storage.
   * Canonical generated bindings use 1..N with 0 reserved for NONE.
   */
  for (i = 0u; i < binding->error_count; ++i) {
    const DataBindNativeErrorBinding *variant = &binding->errors[i];
    if (variant->size < sizeof(*variant) ||
        variant->idl_type_name == NULL ||
        variant->idl_type_name[0] == '\0' ||
        variant->kind_value != (uint32_t)(i + 1u) ||
        variant->data_resolver == NULL ||
        variant->payload_offset > binding->error_envelope_bytes)
      return service_native_error_fail(
          error, DATA_BIND_ERR_SCHEMA,
          variant->idl_type_name,
          "Typed-error variant metadata is not canonical");
  }

  memcpy(&kind, base + binding->error_kind_offset, sizeof(kind));
  if (kind == 0u) return DATA_BIND_OK;

  for (i = 0u; i < binding->error_count; ++i) {
    if (binding->errors[i].kind_value == kind) {
      active = &binding->errors[i];
      break;
    }
  }
  if (active == NULL)
    return service_native_error_fail(
        error, DATA_BIND_ERR_TYPE_MISMATCH, NULL,
        "Typed-error discriminator does not match a generated Service error");

  /*
   * Resolve and bounds-check every generated payload before mutating the
   * active one. This makes malformed binding metadata fail closed regardless
   * of which variant is active.
   */
  for (i = 0u; i < binding->error_count; ++i) {
    const DataBindNativeErrorBinding *variant = &binding->errors[i];
    const cmeta_data_desc *data = NULL;
    DataBindError resolver_error = DATA_BIND_ERROR_INIT;
    DataBindStatus status =
        variant->data_resolver(&data, &resolver_error);
    size_t payload_bytes;
    size_t payload_end;
    size_t kind_end;

    if (status != DATA_BIND_OK)
      return service_native_error_fail(
          error, status, variant->idl_type_name, "%s",
          resolver_error.message[0] != '\0'
              ? resolver_error.message
              : "Typed-error CMeta resolver failed");
    if (!cmeta_data_desc_valid(data) ||
        data->storage_type == NULL ||
        data->storage_type->align == 0u)
      return service_native_error_fail(
          error, DATA_BIND_ERR_SCHEMA, variant->idl_type_name,
          "Typed-error payload CMeta descriptor is invalid");

    payload_bytes = data->storage_type->size;
    if (variant->payload_offset > binding->error_envelope_bytes ||
        payload_bytes >
            binding->error_envelope_bytes - variant->payload_offset)
      return service_native_error_fail(
          error, DATA_BIND_ERR_SCHEMA, variant->idl_type_name,
          "Typed-error payload lies outside the generated envelope");

    payload_end = variant->payload_offset + payload_bytes;
    kind_end = binding->error_kind_offset + binding->error_kind_bytes;
    if (variant->payload_offset < kind_end &&
        binding->error_kind_offset < payload_end)
      return service_native_error_fail(
          error, DATA_BIND_ERR_SCHEMA, variant->idl_type_name,
          "Typed-error payload overlaps the envelope discriminator");

    if (payload_bytes != 0u &&
        ((uintptr_t)(base + variant->payload_offset) %
         data->storage_type->align) != 0u)
      return service_native_error_fail(
          error, DATA_BIND_ERR_TYPE_MISMATCH, variant->idl_type_name,
          "Typed-error payload storage is not correctly aligned");

    if (variant == active) active_data = data;
  }

  if (active_data == NULL)
    return service_native_error_fail(
        error, DATA_BIND_ERR_SCHEMA, active->idl_type_name,
        "Active typed-error payload descriptor is unavailable");

  {
    cmeta_status status = cmeta_data_value_restore_zero(
        active_data, base + active->payload_offset);
    if (status != CMETA_OK)
      return service_native_error_fail(
          error,
          status == CMETA_OUT_OF_MEMORY
              ? DATA_BIND_ERR_OOM
              : DATA_BIND_ERR_RUNTIME,
          active->idl_type_name,
          "Canonical CMeta lifecycle could not restore typed-error payload");
  }

  memset(base, 0, binding->error_envelope_bytes);
  service_native_error_clear(error);
  return DATA_BIND_OK;
}

static int plan_diag_header_valid(
    const DataBindBindingPlanDiagnostic *diagnostic) {
  return diagnostic == NULL ||
         diagnostic->size >=
             offsetof(DataBindBindingPlanDiagnostic, status) +
                 sizeof(diagnostic->status);
}

static void plan_diag_clear(DataBindBindingPlanDiagnostic *diagnostic) {
  size_t size;
  if (diagnostic == NULL) return;
  size = plan_out_size(diagnostic->size, sizeof(*diagnostic));
  memset(diagnostic, 0, size);
  if (size >= sizeof(size_t)) diagnostic->size = size;
  if (size >= offsetof(DataBindBindingPlanDiagnostic, status) +
                  sizeof(diagnostic->status))
    diagnostic->status = DATA_BIND_OK;
}

static DataBindStatus plan_diag_fail(
    DataBindBindingPlanDiagnostic *diagnostic, DataBindStatus status,
    const char *schema_field, const char *function_param,
    const char *fmt, ...) {
  va_list ap;
  size_t size;

  if (diagnostic == NULL) return status;
  size = plan_out_size(diagnostic->size, sizeof(*diagnostic));
  memset(diagnostic, 0, size);
  if (size >= sizeof(size_t)) diagnostic->size = size;
  if (size >= offsetof(DataBindBindingPlanDiagnostic, status) +
                  sizeof(diagnostic->status))
    diagnostic->status = status;
  if (size >= offsetof(DataBindBindingPlanDiagnostic, schema_field) +
                  sizeof(diagnostic->schema_field))
    snprintf(diagnostic->schema_field, sizeof(diagnostic->schema_field),
             "%s", schema_field != NULL ? schema_field : "");
  if (size >= offsetof(DataBindBindingPlanDiagnostic, function_param) +
                  sizeof(diagnostic->function_param))
    snprintf(diagnostic->function_param, sizeof(diagnostic->function_param),
             "%s", function_param != NULL ? function_param : "");
  if (size >= offsetof(DataBindBindingPlanDiagnostic, message) +
                  sizeof(diagnostic->message)) {
    va_start(ap, fmt);
    vsnprintf(diagnostic->message, sizeof(diagnostic->message), fmt, ap);
    va_end(ap);
  }
  return status;
}

static DataBindStatus plan_message_fail(
    DataBindBindingPlanDiagnostic *diagnostic,
    const DataBindMessagePlanDiagnostic *message,
    const char *fallback_field,
    const char *fallback_text) {
  DataBindStatus status =
      message != NULL && message->status != DATA_BIND_OK
          ? message->status
          : DATA_BIND_ERR_SCHEMA;
  const char *field =
      message != NULL && message->schema_field[0] != '\0'
          ? message->schema_field
          : fallback_field;
  const char *text =
      message != NULL && message->message[0] != '\0'
          ? message->message
          : fallback_text;
  return plan_diag_fail(
      diagnostic, status, field, NULL, "%s",
      text != NULL ? text : "MessagePlan compilation failed");
}

static char *plan_strdup(const char *text) {
  size_t length;
  char *copy;
  if (text == NULL) return NULL;
  length = strlen(text);
  if (length == SIZE_MAX) return NULL;
  copy = (char *)malloc(length + 1u);
  if (copy == NULL) return NULL;
  memcpy(copy, text, length + 1u);
  return copy;
}

static char *plan_operation_id(const char *service, const char *operation) {
  size_t a;
  size_t b;
  char *result;
  if (service == NULL || operation == NULL) return NULL;
  a = strlen(service);
  b = strlen(operation);
  if (a > SIZE_MAX - b - 2u) return NULL;
  result = (char *)malloc(a + b + 2u);
  if (result == NULL) return NULL;
  memcpy(result, service, a);
  result[a] = '.';
  memcpy(result + a + 1u, operation, b + 1u);
  return result;
}

static const cmeta_data_struct_shape *plan_struct_shape(
    const DataBindNativeTypeBinding *binding) {
  if (binding == NULL || binding->data == NULL ||
      binding->data->kind != CMETA_DATA_STRUCT ||
      binding->data->shape == NULL)
    return NULL;
  return (const cmeta_data_struct_shape *)binding->data->shape;
}

static const cmeta_data_field_desc *plan_native_field(
    const DataBindNativeTypeBinding *binding, const char *name) {
  return cmeta_data_struct_find_field(plan_struct_shape(binding), name);
}

static const DataBindNativeStateBinding *plan_state_binding(
    const DataBindNativeStateBinding *bindings, size_t count,
    const char *name) {
  size_t i;
  if (bindings == NULL || name == NULL) return NULL;
  for (i = 0u; i < count; ++i) {
    const DataBindNativeStateBinding *state = &bindings[i];
    if (state->field_name != NULL && strcmp(state->field_name, name) == 0)
      return state;
  }
  return NULL;
}

static const DataBindNativeStateBinding *plan_presence(
    const DataBindNativeTypeBinding *binding, const char *name) {
  return binding != NULL
             ? plan_state_binding(binding->presence, binding->presence_count, name)
             : NULL;
}

static const DataBindNativeStateBinding *plan_null(
    const DataBindNativeTypeBinding *binding, const char *name) {
  return binding != NULL
             ? plan_state_binding(binding->nulls, binding->null_count, name)
             : NULL;
}

static const cmeta_type_desc *plan_param_value_type(
    const cmeta_param_desc *param, int *indirect) {
  if (indirect != NULL) *indirect = 0;
  if (param == NULL || param->type == NULL) return NULL;
  if (param->type->kind == CMETA_T_POINTER) {
    if (indirect != NULL) *indirect = 1;
    return param->type->pointee;
  }
  return param->type;
}

static int plan_param_is_receiver(const cmeta_param_desc *param) {
  return param != NULL &&
         (param->flags & CMETA_PARAM_RECEIVER) != 0u;
}

static size_t plan_find_param_by_name(
    const cmeta_function_desc *function, const char *name) {
  size_t i;
  if (function == NULL || name == NULL) return SIZE_MAX;
  for (i = 0u; i < function->param_count; ++i) {
    const cmeta_param_desc *param = cmeta_function_param(function, i);
    if (param != NULL && !plan_param_is_receiver(param) &&
        param->name != NULL && strcmp(param->name, name) == 0)
      return i;
  }
  return SIZE_MAX;
}

static size_t plan_find_root_param(
    const cmeta_function_desc *function,
    const cmeta_type_desc *type,
    cmeta_param_flags exact_direction,
    int *indirect) {
  size_t i;
  size_t found = SIZE_MAX;
  int found_indirect = 0;

  if (function == NULL || type == NULL) return SIZE_MAX;

  for (i = 0u; i < function->param_count; ++i) {
    const cmeta_param_desc *param = cmeta_function_param(function, i);
    const cmeta_type_desc *value_type;
    int param_indirect = 0;

    if (plan_param_is_receiver(param) ||
        (param->flags & CMETA_PARAM_DIRECTION_MASK) != exact_direction)
      continue;
    value_type = plan_param_value_type(param, &param_indirect);
    if (value_type == NULL || !cmeta_type_equal(value_type, type))
      continue;
    if (found != SIZE_MAX) return SIZE_MAX - 1u;
    found = i;
    found_indirect = param_indirect;
  }

  if (found != SIZE_MAX && indirect != NULL) *indirect = found_indirect;
  return found;
}

static int plan_param_type_matches_data(
    const cmeta_param_desc *param,
    const cmeta_data_desc *data,
    cmeta_param_flags exact_direction,
    int *indirect) {
  const cmeta_type_desc *value_type;
  if (param == NULL || !cmeta_data_desc_valid(data) ||
      (param->flags & CMETA_PARAM_DIRECTION_MASK) != exact_direction)
    return 0;
  value_type = plan_param_value_type(param, indirect);
  return value_type != NULL && data->storage_type != NULL &&
         cmeta_type_equal(value_type, data->storage_type);
}

static DataBindStatus plan_project_address(
    const DataBindBindingProjection *projection,
    const DataBindServiceOperation *operation,
    const DataBindSchemaField *field,
    DataBindBindingDirection direction,
    DataBindBindingAddress *out,
    DataBindBindingPlanDiagnostic *diagnostic) {
  DataBindError error = DATA_BIND_ERROR_INIT;
  DataBindStatus status;

  if (projection == NULL || projection->size < sizeof(*projection) ||
      projection->abi_version != DATA_BIND_BINDING_PLAN_ABI_VERSION ||
      projection->id == NULL || projection->id[0] == '\0' ||
      projection->project_field == NULL || field == NULL || out == NULL)
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_INVALID_ARG,
                          field != NULL ? field->name : NULL, NULL,
                          "Invalid BindingPlan projection adapter");

  *out = (DataBindBindingAddress)DATA_BIND_BINDING_ADDRESS_INIT;
  status = projection->project_field(
      projection->context, operation, field, direction, out, &error);
  if (status != DATA_BIND_OK)
    return plan_diag_fail(
        diagnostic, status, field->name, NULL,
        "%s", error.message[0] != '\0'
                  ? error.message
                  : "Projection adapter rejected logical field");

  if (out->size < sizeof(*out) ||
      out->binding_class < DATA_BIND_BINDING_VALUE ||
      out->binding_class > DATA_BIND_BINDING_ERROR)
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_SCHEMA,
                          field->name, NULL,
                          "Projection adapter returned invalid BindingAddress");

  return DATA_BIND_OK;
}

static void plan_entry_owned_clear(DataBindBindingPlanEntryOwned *entry) {
  if (entry == NULL) return;
  free(entry->space);
  free(entry->name);
  free(entry->schema_field);
  free(entry->function_param);
  free(entry->default_value);
  free(entry->format);
  memset(entry, 0, sizeof(*entry));
}

static int plan_entry_set_strings(
    DataBindBindingPlanEntryOwned *entry, const char *space, const char *name,
    const char *schema_field, const char *function_param,
    const char *default_value, const char *format) {
  entry->space = plan_strdup(space);
  entry->name = plan_strdup(name);
  entry->schema_field = plan_strdup(schema_field);
  entry->function_param = plan_strdup(function_param);
  entry->default_value = plan_strdup(default_value);
  entry->format = plan_strdup(format);

  if ((space != NULL && entry->space == NULL) ||
      (name != NULL && entry->name == NULL) ||
      (schema_field != NULL && entry->schema_field == NULL) ||
      (function_param != NULL && entry->function_param == NULL) ||
      (default_value != NULL && entry->default_value == NULL) ||
      (format != NULL && entry->format == NULL))
    return 0;

  entry->view.address.space = entry->space;
  entry->view.address.name = entry->name;
  entry->view.schema_field = entry->schema_field;
  entry->view.function_param = entry->function_param;
  entry->view.default_value = entry->default_value;
  entry->view.format = entry->format;
  return 1;
}


static int plan_return_value_safe(const cmeta_data_desc *data) {
  const cmeta_trait_flags required =
      CMETA_TRAIT_TRIVIAL_COPY | CMETA_TRAIT_TRIVIAL_DESTROY;
  if (!cmeta_data_desc_valid(data) || data->storage_type == NULL)
    return 0;
  return cmeta_type_require_traits(data->storage_type, required) == CMETA_OK;
}

static DataBindStatus plan_compile_ingress(
    DataBind *codec, const DataBindServiceOperation *operation,
    const DataBindBindingProjection *projection,
    const DataBindServiceNativeBinding *native,
    DataBindBindingPlan *plan, unsigned char *param_used,
    DataBindBindingPlanDiagnostic *diagnostic) {
  const cmeta_data_struct_shape *shape = plan_struct_shape(native->request);
  size_t field_count =
      data_bind_schema_field_count(codec, operation->request_type);
  int root_indirect = 0;
  size_t root_param = plan_find_root_param(
      native->function, native->request->data->storage_type,
      CMETA_PARAM_IN, &root_indirect);
  size_t i;

  if (root_param == SIZE_MAX - 1u)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_TYPE_MISMATCH, operation->request_type, NULL,
        "More than one reflected IN parameter matches request type '%s'",
        operation->request_type);

  plan->has_request_root_param = root_param != SIZE_MAX;
  plan->request_root_param = root_param;
  if (plan->has_request_root_param) {
    param_used[root_param] = 1u;
    plan->param_ingress[root_param] = 1u;
    /* Request root storage belongs to frame.request, outside parameter slots. */
  }
  plan->ingress = (DataBindBindingPlanEntryOwned *)calloc(
      field_count, sizeof(*plan->ingress));
  if (field_count != 0u && plan->ingress == NULL)
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_OOM, NULL, NULL,
                          "Could not allocate ingress BindingPlan");

  for (i = 0u; i < field_count; ++i) {
    DataBindSchemaField field = DATA_BIND_SCHEMA_FIELD_INIT;
    DataBindBindingPlanEntryOwned *owned = &plan->ingress[i];
    DataBindBindingPlanEntry *entry = &owned->view;
    DataBindBindingAddress address = DATA_BIND_BINDING_ADDRESS_INIT;
    const cmeta_data_field_desc *native_field;
    const DataBindNativeStateBinding *presence;
    const DataBindNativeStateBinding *null_state;
    const cmeta_param_desc *param;
    size_t param_index;
    int indirect = 0;
    DataBindStatus status;

    if (!data_bind_schema_field_at(codec, operation->request_type, i, &field))
      return plan_diag_fail(diagnostic, DATA_BIND_ERR_SCHEMA, NULL, NULL,
                            "Could not reflect request field %zu", i);

    native_field = &shape->fields[i];
    if (native_field->name == NULL ||
        strcmp(native_field->name, field.name) != 0)
      native_field = plan_native_field(native->request, field.name);
    if (native_field == NULL || native_field->value == NULL)
      return plan_diag_fail(diagnostic, DATA_BIND_ERR_TYPE_MISMATCH,
                            field.name, NULL,
                            "Native request field '%s' is unavailable",
                            field.name);

    status = plan_project_address(
        projection, operation, &field, DATA_BIND_BINDING_INGRESS,
        &address, diagnostic);
    if (status != DATA_BIND_OK) return status;
    address.ordinal = i;

    presence = plan_presence(native->request, field.name);
    null_state = plan_null(native->request, field.name);

    if (root_param != SIZE_MAX) {
      param_index = root_param;
      param = cmeta_function_param(native->function, param_index);
      indirect = root_indirect;

      if (field.is_optional && presence == NULL)
        return plan_diag_fail(
            diagnostic, DATA_BIND_ERR_SCHEMA, field.name, param->name,
            "Optional root request field '%s' lacks native presence metadata",
            field.name);
      if (field.is_nullable && null_state == NULL)
        return plan_diag_fail(
            diagnostic, DATA_BIND_ERR_SCHEMA, field.name, param->name,
            "Nullable root request field '%s' lacks native null metadata",
            field.name);
    } else {
      param_index = plan_find_param_by_name(native->function, field.name);
      if (param_index == SIZE_MAX)
        return plan_diag_fail(
            diagnostic, DATA_BIND_ERR_TYPE_MISMATCH, field.name, NULL,
            "No reflected IN parameter binds request field '%s'", field.name);
      param = cmeta_function_param(native->function, param_index);
      if (!plan_param_type_matches_data(param, native_field->value,
                                        CMETA_PARAM_IN, &indirect))
        return plan_diag_fail(
            diagnostic, DATA_BIND_ERR_TYPE_MISMATCH, field.name, param->name,
            "Reflected IN parameter '%s' does not match request field '%s'",
            param->name, field.name);
      if (param_used[param_index])
        return plan_diag_fail(
            diagnostic, DATA_BIND_ERR_SCHEMA, field.name, param->name,
            "Function parameter '%s' is bound more than once", param->name);
      if (field.is_optional && !field.has_default)
        return plan_diag_fail(
            diagnostic, DATA_BIND_ERR_SCHEMA, field.name, param->name,
            "Direct optional parameter '%s' has no native presence/default "
            "representation", param->name);
      if (field.is_nullable)
        return plan_diag_fail(
            diagnostic, DATA_BIND_ERR_SCHEMA, field.name, param->name,
            "Direct nullable parameter '%s' has no native null-state "
            "representation", param->name);
      param_used[param_index] = 1u;
      plan->param_ingress[param_index] = 1u;
      plan->param_data[param_index] = native_field->value;
      presence = NULL;
      null_state = NULL;
    }

    *entry = (DataBindBindingPlanEntry)DATA_BIND_BINDING_PLAN_ENTRY_INIT;
    entry->direction = DATA_BIND_BINDING_INGRESS;
    entry->address = address;
    entry->function_param_index = param_index;
    entry->data = native_field->value;
    owned->native_plan = data_bind_message_plan_internal_field_plan(
        plan->request_message, field.name);
    if (owned->native_plan == NULL)
      return plan_diag_fail(diagnostic, DATA_BIND_ERR_SCHEMA, field.name, NULL,
                            "Compiled MessagePlan field admission is unavailable");
    entry->native_offset =
        root_param != SIZE_MAX ? native_field->offset : 0u;
    entry->parameter_indirect = indirect;
    entry->required = !field.is_optional && !field.has_default;
    entry->has_default = field.has_default;
    entry->nullable = field.is_nullable;

    if (presence != NULL) {
      entry->has_presence = 1;
      entry->presence_offset = presence->byte_offset;
      entry->presence_bit = presence->bit;
    }
    if (null_state != NULL) {
      entry->has_null = 1;
      entry->null_offset = null_state->byte_offset;
      entry->null_bit = null_state->bit;
    }

    if (!plan_entry_set_strings(
            owned, address.space, address.name, field.name, param->name,
            field.has_default ? field.default_value : NULL, field.format))
      return plan_diag_fail(diagnostic, DATA_BIND_ERR_OOM, field.name,
                            param->name,
                            "Could not copy ingress BindingPlan metadata");
    plan->ingress_count = i + 1u;

  }

  return DATA_BIND_OK;
}

static DataBindStatus plan_compile_egress(
    DataBind *codec, const DataBindServiceOperation *operation,
    const DataBindBindingProjection *projection,
    const DataBindServiceNativeBinding *native,
    DataBindBindingPlan *plan, unsigned char *param_used,
    DataBindBindingPlanDiagnostic *diagnostic) {
  const cmeta_data_struct_shape *shape;
  size_t field_count;
  size_t root_param = SIZE_MAX;
  int root_indirect = 0;
  int use_return = 0;
  size_t i;

  if (strcmp(operation->response_type, "void") == 0) {
    if (native->function->return_type == NULL ||
        !cmeta_type_equal(native->function->return_type, &cmeta_type_void))
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_TYPE_MISMATCH,
          operation->response_type, NULL,
          "void Service response requires a void native return type");
    return DATA_BIND_OK;
  }
  if (native->response == NULL)
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_SCHEMA,
                          operation->response_type, NULL,
                          "Service response requires a native type binding");

  shape = plan_struct_shape(native->response);
  field_count = data_bind_schema_field_count(codec, operation->response_type);

  root_param = plan_find_root_param(
      native->function, native->response->data->storage_type,
      CMETA_PARAM_OUT, &root_indirect);
  if (root_param == SIZE_MAX - 1u)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_TYPE_MISMATCH, operation->response_type, NULL,
        "More than one reflected OUT parameter matches response type '%s'",
        operation->response_type);

  if (native->function->return_type != NULL &&
      native->function->return_type->kind == CMETA_T_POINTER &&
      native->function->return_type->pointee != NULL &&
      cmeta_type_equal(native->function->return_type->pointee,
                       native->response->data->storage_type))
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_TYPE_MISMATCH, operation->response_type, NULL,
        "Pointer return for response '%s' has no canonical ownership contract; "
        "use caller-provided OUT storage",
        operation->response_type);

  if (native->function->return_type != NULL &&
      native->function->return_type->kind != CMETA_T_POINTER &&
      cmeta_type_equal(native->function->return_type,
                       native->response->data->storage_type)) {
    if (!plan_return_value_safe(native->response->data))
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_TYPE_MISMATCH,
          operation->response_type, NULL,
          "By-value response '%s' lacks trivial copy/destroy ownership traits",
          operation->response_type);
    use_return = 1;
  }

  if (root_param != SIZE_MAX && use_return)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_SCHEMA, operation->response_type, NULL,
        "Response '%s' is represented by both return value and OUT parameter",
        operation->response_type);

  plan->response_uses_return = use_return;
  plan->has_response_root_param = root_param != SIZE_MAX;
  plan->response_root_param = root_param;
  if (plan->has_response_root_param) {
    param_used[root_param] = 1u;
    plan->param_egress[root_param] = 1u;
    plan->param_data[root_param] = native->response->data;
  }

  plan->egress = (DataBindBindingPlanEntryOwned *)calloc(
      field_count, sizeof(*plan->egress));
  if (field_count != 0u && plan->egress == NULL)
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_OOM, NULL, NULL,
                          "Could not allocate egress BindingPlan");

  for (i = 0u; i < field_count; ++i) {
    DataBindSchemaField field = DATA_BIND_SCHEMA_FIELD_INIT;
    DataBindBindingPlanEntryOwned *owned = &plan->egress[i];
    DataBindBindingPlanEntry *entry = &owned->view;
    DataBindBindingAddress address = DATA_BIND_BINDING_ADDRESS_INIT;
    const cmeta_data_field_desc *native_field;
    const DataBindNativeStateBinding *presence;
    const DataBindNativeStateBinding *null_state;
    const cmeta_param_desc *param = NULL;
    size_t param_index = SIZE_MAX;
    int indirect = 0;
    DataBindStatus status;

    if (!data_bind_schema_field_at(codec, operation->response_type, i, &field))
      return plan_diag_fail(diagnostic, DATA_BIND_ERR_SCHEMA, NULL, NULL,
                            "Could not reflect response field %zu", i);

    native_field = &shape->fields[i];
    if (native_field->name == NULL ||
        strcmp(native_field->name, field.name) != 0)
      native_field = plan_native_field(native->response, field.name);
    if (native_field == NULL || native_field->value == NULL)
      return plan_diag_fail(diagnostic, DATA_BIND_ERR_TYPE_MISMATCH,
                            field.name, NULL,
                            "Native response field '%s' is unavailable",
                            field.name);

    status = plan_project_address(
        projection, operation, &field, DATA_BIND_BINDING_EGRESS,
        &address, diagnostic);
    if (status != DATA_BIND_OK) return status;
    address.ordinal = i;

    presence = plan_presence(native->response, field.name);
    null_state = plan_null(native->response, field.name);

    if (root_param != SIZE_MAX) {
      param_index = root_param;
      param = cmeta_function_param(native->function, param_index);
      indirect = root_indirect;

      if (field.is_optional && presence == NULL)
        return plan_diag_fail(
            diagnostic, DATA_BIND_ERR_SCHEMA, field.name, param->name,
            "Optional root response field '%s' lacks native presence metadata",
            field.name);
      if (field.is_nullable && null_state == NULL)
        return plan_diag_fail(
            diagnostic, DATA_BIND_ERR_SCHEMA, field.name, param->name,
            "Nullable root response field '%s' lacks native null metadata",
            field.name);
    } else if (!use_return) {
      param_index = plan_find_param_by_name(native->function, field.name);
      if (param_index == SIZE_MAX)
        return plan_diag_fail(
            diagnostic, DATA_BIND_ERR_TYPE_MISMATCH, field.name, NULL,
            "No reflected OUT parameter binds response field '%s'", field.name);
      param = cmeta_function_param(native->function, param_index);
      if (!plan_param_type_matches_data(param, native_field->value,
                                        CMETA_PARAM_OUT, &indirect))
        return plan_diag_fail(
            diagnostic, DATA_BIND_ERR_TYPE_MISMATCH, field.name, param->name,
            "Reflected OUT parameter '%s' does not match response field '%s'",
            param->name, field.name);
      if (param_used[param_index])
        return plan_diag_fail(
            diagnostic, DATA_BIND_ERR_SCHEMA, field.name, param->name,
            "Function parameter '%s' is bound more than once", param->name);
      if (field.is_optional)
        return plan_diag_fail(
            diagnostic, DATA_BIND_ERR_SCHEMA, field.name, param->name,
            "Direct optional OUT parameter '%s' has no native presence "
            "representation", param->name);
      if (field.is_nullable)
        return plan_diag_fail(
            diagnostic, DATA_BIND_ERR_SCHEMA, field.name, param->name,
            "Direct nullable OUT parameter '%s' has no native null-state "
            "representation", param->name);
      param_used[param_index] = 1u;
      plan->param_egress[param_index] = 1u;
      plan->param_data[param_index] = native_field->value;
      presence = NULL;
      null_state = NULL;
    } else if (field.is_optional && presence == NULL) {
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA, field.name, NULL,
          "Optional returned response field '%s' lacks native presence metadata",
          field.name);
    } else if (field.is_nullable && null_state == NULL) {
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA, field.name, NULL,
          "Nullable returned response field '%s' lacks native null metadata",
          field.name);
    }

    *entry = (DataBindBindingPlanEntry)DATA_BIND_BINDING_PLAN_ENTRY_INIT;
    entry->direction = DATA_BIND_BINDING_EGRESS;
    entry->address = address;
    entry->function_param_index = param_index;
    entry->data = native_field->value;
    owned->native_plan = data_bind_message_plan_internal_field_plan(
        plan->response_message, field.name);
    if (owned->native_plan == NULL)
      return plan_diag_fail(diagnostic, DATA_BIND_ERR_SCHEMA, field.name, NULL,
                            "Compiled MessagePlan field admission is unavailable");
    entry->native_offset =
        (root_param != SIZE_MAX || use_return) ? native_field->offset : 0u;
    entry->parameter_indirect = indirect;
    entry->target_is_return = use_return;
    entry->required = 1;
    entry->nullable = field.is_nullable;

    if (presence != NULL) {
      entry->has_presence = 1;
      entry->presence_offset = presence->byte_offset;
      entry->presence_bit = presence->bit;
    }
    if (null_state != NULL) {
      entry->has_null = 1;
      entry->null_offset = null_state->byte_offset;
      entry->null_bit = null_state->bit;
    }

    if (!plan_entry_set_strings(
            owned, address.space, address.name, field.name,
            param != NULL ? param->name : NULL, NULL, field.format))
      return plan_diag_fail(diagnostic, DATA_BIND_ERR_OOM, field.name,
                            param != NULL ? param->name : NULL,
                            "Could not copy egress BindingPlan metadata");
    plan->egress_count = i + 1u;
  }

  return DATA_BIND_OK;
}


static DataBindStatus plan_compile_errors(
    DataBind *codec, const char *service_name, const char *operation_name,
    const DataBindServiceOperation *operation,
    const DataBindServiceNativeBinding *native,
    DataBindBindingPlan *plan, unsigned char *param_used,
    DataBindBindingPlanDiagnostic *diagnostic) {
  const cmeta_param_desc *param;
  size_t i;

  if (operation == NULL || native == NULL || plan == NULL ||
      param_used == NULL)
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
                          "Invalid typed-error BindingPlan arguments");

  if (operation->error_count == 0u) {
    if (native->size >= sizeof(*native) &&
        (native->errors != NULL || native->error_count != 0u ||
         native->error_envelope_bytes != 0u ||
         native->error_kind_bytes != 0u))
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA, NULL, NULL,
          "Non-throws Service published typed-error native metadata");
    return DATA_BIND_OK;
  }

  if (native->size < sizeof(*native) || native->errors == NULL ||
      native->error_count != operation->error_count ||
      native->error_param_index >= native->function->param_count ||
      native->error_envelope_bytes == 0u ||
      native->error_kind_bytes != sizeof(uint32_t) ||
      native->error_kind_offset > native->error_envelope_bytes ||
      native->error_envelope_bytes - native->error_kind_offset <
          native->error_kind_bytes)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_SCHEMA, NULL, NULL,
        "Typed-error Service native envelope metadata is incomplete");

  param = cmeta_function_param(
      native->function, native->error_param_index);
  if ((param->flags & CMETA_PARAM_DIRECTION_MASK) != CMETA_PARAM_OUT ||
      (param->flags & CMETA_PARAM_BORROWED) == 0 ||
      param->type == NULL || param->type->kind != CMETA_T_POINTER ||
      param->type->pointee == NULL ||
      param->type->pointee->size != native->error_envelope_bytes)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_TYPE_MISMATCH, NULL,
        param->name,
        "Typed-error function parameter does not match generated envelope ABI");

  if (param_used[native->error_param_index])
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_SCHEMA, NULL, param->name,
        "Typed-error function parameter is already owned by another binding");

  plan->errors = (DataBindBindingPlanEntryOwned *)calloc(
      operation->error_count, sizeof(*plan->errors));
  plan->error_native_bindings = (DataBindNativeTypeBinding *)calloc(
      operation->error_count, sizeof(*plan->error_native_bindings));
  plan->error_messages = (DataBindMessagePlan **)calloc(
      operation->error_count, sizeof(*plan->error_messages));
  if (plan->errors == NULL || plan->error_native_bindings == NULL ||
      plan->error_messages == NULL)
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_OOM, NULL, param->name,
                          "Could not allocate typed-error BindingPlan entries");
  plan->error_count = operation->error_count;

  for (i = 0u; i < operation->error_count; ++i) {
    const DataBindNativeErrorBinding *binding = &native->errors[i];
    DataBindBindingPlanEntryOwned *owned = &plan->errors[i];
    DataBindBindingPlanEntry *entry = &owned->view;
    DataBindNativeTypeBinding *payload_binding;
    const cmeta_data_desc *data = NULL;
    const char *name = data_bind_service_operation_error_at(
        codec, service_name, operation_name, i);
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBindStatus status;

    if (name == NULL || binding->size < sizeof(*binding) ||
        binding->idl_type_name == NULL ||
        strcmp(binding->idl_type_name, name) != 0 ||
        binding->kind_value != (uint32_t)(i + 1u) ||
        binding->data_resolver == NULL ||
        binding->payload_offset > native->error_envelope_bytes)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA, name, param->name,
          "Typed-error native variant %zu does not match the throws contract",
          i);

    status = binding->data_resolver(&data, &error);
    if (status != DATA_BIND_OK || !cmeta_data_desc_valid(data) ||
        data->storage_type == NULL)
      return plan_diag_fail(
          diagnostic,
          status != DATA_BIND_OK ? status : DATA_BIND_ERR_SCHEMA,
          name, param->name, "%s",
          error.message[0] != '\0'
              ? error.message
              : "Typed-error payload CMeta descriptor is unavailable");

    {
      DataBindMessagePlanDiagnostic message_diagnostic =
          DATA_BIND_MESSAGE_PLAN_DIAGNOSTIC_INIT;
      plan->error_native_bindings[i] = (DataBindNativeTypeBinding)
          DATA_BIND_NATIVE_TYPE_BINDING_INIT(name, data);
      payload_binding = &plan->error_native_bindings[i];
      status = data_bind_message_plan_compile(
          codec, name, payload_binding,
          &plan->error_messages[i], &message_diagnostic);
      if (status != DATA_BIND_OK)
        return plan_message_fail(
            diagnostic, &message_diagnostic, name,
            "Typed-error MessagePlan compilation failed");
    }

    if (binding->payload_offset > native->error_envelope_bytes ||
        data->storage_type->size >
            native->error_envelope_bytes - binding->payload_offset)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA, name, param->name,
          "Typed-error payload lies outside the generated error envelope");

    if (data->storage_type->align == 0u ||
        param->type->pointee->align == 0u ||
        param->type->pointee->align % data->storage_type->align != 0u ||
        binding->payload_offset % data->storage_type->align != 0u)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA, name, param->name,
          "Typed-error payload is not aligned within the envelope");
    if (binding->payload_offset <
            native->error_kind_offset + native->error_kind_bytes &&
        native->error_kind_offset <
            binding->payload_offset + data->storage_type->size)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA, name, param->name,
          "Typed-error payload overlaps the envelope discriminator");

    *entry = (DataBindBindingPlanEntry)DATA_BIND_BINDING_PLAN_ENTRY_INIT;
    entry->direction = DATA_BIND_BINDING_EGRESS;
    entry->address.binding_class = DATA_BIND_BINDING_ERROR;
    entry->address.ordinal = i;
    entry->function_param_index = native->error_param_index;
    entry->data = data;
    owned->native_plan = data_bind_message_plan_internal_root_plan(
        plan->error_messages[i]);
    entry->native_offset = binding->payload_offset;
    entry->parameter_indirect = 1;
    entry->required = 1;

    if (!plan_entry_set_strings(
            owned, "service.error", name, name, param->name, NULL, NULL))
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_OOM, name, param->name,
          "Could not copy typed-error BindingPlan metadata");
  }

  plan->error_param_index = native->error_param_index;
  plan->error_envelope_bytes = native->error_envelope_bytes;
  plan->error_kind_offset = native->error_kind_offset;
  plan->error_kind_bytes = native->error_kind_bytes;
  plan->has_error_param = 1;
  param_used[native->error_param_index] = 1u;
  plan->param_egress[native->error_param_index] = 1u;
  return DATA_BIND_OK;
}

void data_bind_binding_plan_free(DataBindBindingPlan *plan) {
  size_t i;
  if (plan == NULL) return;
  for (i = 0u; i < plan->ingress_count; ++i)
    plan_entry_owned_clear(&plan->ingress[i]);
  for (i = 0u; i < plan->egress_count; ++i)
    plan_entry_owned_clear(&plan->egress[i]);
  for (i = 0u; i < plan->error_count; ++i) {
    plan_entry_owned_clear(&plan->errors[i]);
    if (plan->error_messages != NULL)
      data_bind_message_plan_free(plan->error_messages[i]);
  }
  free(plan->error_messages);
  free(plan->error_native_bindings);
  free(plan->errors);
  data_bind_message_plan_free(plan->request_message);
  data_bind_message_plan_free(plan->response_message);
  free(plan->param_data);
  free(plan->param_ingress);
  free(plan->param_egress);
  free(plan->ingress);
  free(plan->egress);
  free(plan->operation_id);
  free(plan->projection_id);
  free(plan);
}

DataBindStatus data_bind_binding_plan_compile_service(
    DataBind *codec, const char *service_name, const char *operation_name,
    const DataBindBindingProjection *projection,
    const DataBindServiceNativeBinding *native,
    DataBindBindingPlan **out_plan,
    DataBindBindingPlanDiagnostic *diagnostic) {
  DataBindServiceOperation operation = DATA_BIND_SERVICE_OPERATION_INIT;
  DataBindBindingPlan *plan = NULL;
  unsigned char *param_used = NULL;
  DataBindStatus status;
  size_t i;

  if (!plan_diag_header_valid(diagnostic)) return DATA_BIND_ERR_INVALID_ARG;
  plan_diag_clear(diagnostic);

  if (out_plan != NULL) *out_plan = NULL;
  if (codec == NULL || service_name == NULL || service_name[0] == '\0' ||
      operation_name == NULL || operation_name[0] == '\0' ||
      projection == NULL || projection->size < sizeof(*projection) ||
      projection->abi_version != DATA_BIND_BINDING_PLAN_ABI_VERSION ||
      projection->id == NULL || projection->id[0] == '\0' ||
      projection->project_field == NULL ||
      native == NULL || out_plan == NULL ||
      native->size <
          offsetof(DataBindServiceNativeBinding, response) +
              sizeof(native->response) ||
      native->abi_version != DATA_BIND_BINDING_PLAN_ABI_VERSION ||
      !cmeta_function_desc_valid(native->function) ||
      native->request == NULL)
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
                          "Invalid DataBind Service BindingPlan arguments");

  if (!data_bind_service_operation_find(codec, service_name, operation_name,
                                        &operation))
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_TYPE_NOT_FOUND, NULL, NULL,
        "DataBind Service operation '%s.%s' was not found",
        service_name, operation_name);

  if (strcmp(operation.response_type, "void") != 0) {
    if (native->response == NULL)
      return plan_diag_fail(diagnostic, DATA_BIND_ERR_SCHEMA,
                            operation.response_type, NULL,
                            "Response native binding is required");
  } else if (native->response != NULL) {
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_SCHEMA, operation.response_type, NULL,
        "void Service response must not publish a native response binding");
  }

  plan = (DataBindBindingPlan *)calloc(1u, sizeof(*plan));
  if (plan == NULL)
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_OOM, NULL, NULL,
                          "Could not allocate DataBind BindingPlan");

  plan->operation_id = plan_operation_id(service_name, operation_name);
  plan->projection_id = plan_strdup(projection->id);
  plan->function = native->function;
  plan->request = native->request;
  plan->response = native->response;
  if (plan->operation_id == NULL || plan->projection_id == NULL) {
    status = plan_diag_fail(diagnostic, DATA_BIND_ERR_OOM, NULL, NULL,
                            "Could not copy BindingPlan identity");
    goto fail;
  }

  {
    DataBindMessagePlanDiagnostic message_diagnostic =
        DATA_BIND_MESSAGE_PLAN_DIAGNOSTIC_INIT;
    status = data_bind_message_plan_compile(
        codec, operation.request_type, native->request,
        &plan->request_message, &message_diagnostic);
    if (status != DATA_BIND_OK) {
      status = plan_message_fail(
          diagnostic, &message_diagnostic, operation.request_type,
          "Request MessagePlan compilation failed");
      goto fail;
    }
  }

  if (strcmp(operation.response_type, "void") != 0) {
    DataBindMessagePlanDiagnostic message_diagnostic =
        DATA_BIND_MESSAGE_PLAN_DIAGNOSTIC_INIT;
    status = data_bind_message_plan_compile(
        codec, operation.response_type, native->response,
        &plan->response_message, &message_diagnostic);
    if (status != DATA_BIND_OK) {
      status = plan_message_fail(
          diagnostic, &message_diagnostic, operation.response_type,
          "Response MessagePlan compilation failed");
      goto fail;
    }
  }

  plan->param_count = native->function->param_count;
  if (plan->param_count != 0u) {
    plan->param_data = (const cmeta_data_desc **)calloc(
        plan->param_count, sizeof(*plan->param_data));
    plan->param_ingress = (unsigned char *)calloc(
        plan->param_count, sizeof(*plan->param_ingress));
    plan->param_egress = (unsigned char *)calloc(
        plan->param_count, sizeof(*plan->param_egress));
    if (plan->param_data == NULL || plan->param_ingress == NULL ||
        plan->param_egress == NULL) {
      status = plan_diag_fail(diagnostic, DATA_BIND_ERR_OOM, NULL, NULL,
                              "Could not allocate function runtime binding map");
      goto fail;
    }
  }

  param_used = (unsigned char *)calloc(
      native->function->param_count != 0u ? native->function->param_count : 1u,
      sizeof(*param_used));
  if (param_used == NULL) {
    status = plan_diag_fail(diagnostic, DATA_BIND_ERR_OOM, NULL, NULL,
                            "Could not allocate function binding map");
    goto fail;
  }

  /*
   * A CMeta receiver is invocation context, not Service schema storage.
   * Preserve its ABI index in the call frame, but never let request/response
   * name or root-type matching claim it as a DataBind field.
   */
  for (i = 0u; i < native->function->param_count; ++i) {
    const cmeta_param_desc *param =
        cmeta_function_param(native->function, i);
    if (plan_param_is_receiver(param))
      param_used[i] = 1u;
  }

  status = plan_compile_ingress(codec, &operation, projection, native,
                                plan, param_used, diagnostic);
  if (status != DATA_BIND_OK) goto fail;

  status = plan_compile_egress(codec, &operation, projection, native,
                               plan, param_used, diagnostic);
  if (status != DATA_BIND_OK) goto fail;

  status = plan_compile_errors(
      codec, service_name, operation_name, &operation, native,
      plan, param_used, diagnostic);
  if (status != DATA_BIND_OK) goto fail;

  for (i = 0u; i < native->function->param_count; ++i) {
    if (!param_used[i]) {
      const cmeta_param_desc *param =
          cmeta_function_param(native->function, i);
      status = plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA, NULL,
          param != NULL ? param->name : NULL,
          "Reflected function parameter '%s' is not owned by the Service "
          "contract; context injection is not admitted by this compiler slice",
          param != NULL && param->name != NULL ? param->name : "<invalid>");
      goto fail;
    }
  }

  free(param_used);
  plan_diag_clear(diagnostic);
  *out_plan = plan;
  return DATA_BIND_OK;

fail:
  free(param_used);
  data_bind_binding_plan_free(plan);
  return status;
}

const char *data_bind_binding_plan_operation_id(
    const DataBindBindingPlan *plan) {
  return plan != NULL ? plan->operation_id : NULL;
}

const char *data_bind_binding_plan_projection_id(
    const DataBindBindingPlan *plan) {
  return plan != NULL ? plan->projection_id : NULL;
}

const cmeta_function_desc *data_bind_binding_plan_function(
    const DataBindBindingPlan *plan) {
  return plan != NULL ? plan->function : NULL;
}

size_t data_bind_binding_plan_ingress_count(
    const DataBindBindingPlan *plan) {
  return plan != NULL ? plan->ingress_count : 0u;
}

size_t data_bind_binding_plan_egress_count(
    const DataBindBindingPlan *plan) {
  return plan != NULL ? plan->egress_count : 0u;
}

static int plan_entry_copy(
    const DataBindBindingPlanEntryOwned *owned,
    DataBindBindingPlanEntry *out) {
  size_t size;
  if (owned == NULL || out == NULL || out->size < sizeof(size_t)) return 0;
  size = plan_out_size(out->size, sizeof(*out));
  memcpy(out, &owned->view, size);
  if (size >= sizeof(size_t)) out->size = size;
  return 1;
}

int data_bind_binding_plan_ingress_at(
    const DataBindBindingPlan *plan, size_t index,
    DataBindBindingPlanEntry *out) {
  if (plan == NULL || index >= plan->ingress_count) return 0;
  return plan_entry_copy(&plan->ingress[index], out);
}

int data_bind_binding_plan_egress_at(
    const DataBindBindingPlan *plan, size_t index,
    DataBindBindingPlanEntry *out) {
  if (plan == NULL || index >= plan->egress_count) return 0;
  return plan_entry_copy(&plan->egress[index], out);
}

size_t data_bind_binding_plan_error_count(
    const DataBindBindingPlan *plan) {
  return plan != NULL ? plan->error_count : 0u;
}

const char *data_bind_binding_plan_error_at(
    const DataBindBindingPlan *plan, size_t index) {
  if (plan == NULL || index >= plan->error_count) return NULL;
  return plan->errors[index].view.schema_field;
}


typedef struct PlanDefaultReaderContext {
  const cserde_token *token;
  int emitted;
} PlanDefaultReaderContext;

static cserde_status plan_default_reader_next(void *context,
                                               cserde_token *out) {
  PlanDefaultReaderContext *state = (PlanDefaultReaderContext *)context;
  if (state == NULL || out == NULL || state->token == NULL)
    return CSERDE_INVALID_ARGUMENT;
  if (state->emitted) return CSERDE_DONE;
  *out = *state->token;
  state->emitted = 1;
  return CSERDE_OK;
}

static const cserde_reader_ops PLAN_DEFAULT_READER_OPS = {
    offsetof(cserde_reader_ops, next) + sizeof(cserde_reader_next_fn),
    CSERDE_READER_OPS_ABI_VERSION,
    plan_default_reader_next};

static int plan_provider_valid_for_input(
    const DataBindBindingProvider *provider) {
  return provider != NULL && provider->size >= sizeof(*provider) &&
         provider->abi_version == DATA_BIND_BINDING_PLAN_ABI_VERSION &&
         provider->open_input != NULL;
}

static int plan_provider_valid_for_output(
    const DataBindBindingProvider *provider) {
  return provider != NULL && provider->size >= sizeof(*provider) &&
         provider->abi_version == DATA_BIND_BINDING_PLAN_ABI_VERSION &&
         provider->begin_output != NULL &&
         provider->write_output != NULL &&
         provider->commit_output != NULL &&
         provider->abort_output != NULL;
}

static DataBindStatus plan_runtime_fail_error(
    DataBindBindingPlanDiagnostic *diagnostic, DataBindStatus status,
    const DataBindBindingPlanEntry *entry, const DataBindError *error,
    const char *fallback) {
  const char *message = fallback;
  if (error != NULL && error->message[0] != '\0') message = error->message;
  return plan_diag_fail(
      diagnostic, status,
      entry != NULL ? entry->schema_field : NULL,
      entry != NULL ? entry->function_param : NULL,
      "%s", message != NULL ? message : "BindingPlan runtime failure");
}

static DataBindStatus plan_frame_preflight(
    const DataBindBindingPlan *plan,
    const DataBindBindingCallFrame *frame,
    DataBindBindingPlanDiagnostic *diagnostic) {
  size_t i;

  if (plan == NULL || frame == NULL || frame->size < sizeof(*frame))
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
                          "Invalid BindingPlan call frame");

  if (frame->param_count < plan->param_count)
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
                          "Call frame exposes too few function parameters");

  if (plan->has_request_root_param) {
    size_t required = plan->request->data->storage_type->size;
    if (frame->request == NULL || frame->request_bytes < required)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL,
          plan->function->params[plan->request_root_param].name,
          "Request root staging storage is missing or too small");
  }

  for (i = 0u; i < plan->param_count; ++i) {
    const cmeta_data_desc *data = plan->param_data[i];
    if (data == NULL) continue;
    if (frame->params == NULL || frame->param_bytes == NULL ||
        frame->params[i] == NULL || data->storage_type == NULL ||
        frame->param_bytes[i] < data->storage_type->size)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL,
          plan->function->params[i].name,
          "Function parameter '%s' staging storage is missing or too small",
          plan->function->params[i].name);
  }

  if (plan->response_uses_return) {
    size_t required = plan->response->data->storage_type->size;
    if (frame->return_value == NULL || frame->return_bytes < required)
      return plan_diag_fail(diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
                            "Return-value staging storage is missing or too small");
  }

  if (plan->has_error_param &&
      (plan->error_param_index >= frame->param_count ||
       frame->params == NULL || frame->param_bytes == NULL ||
       frame->params[plan->error_param_index] == NULL ||
       frame->param_bytes[plan->error_param_index] <
           plan->error_envelope_bytes))
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL,
        plan->function->params[plan->error_param_index].name,
        "Typed-error envelope staging storage is missing or too small");

  if (plan->has_error_param &&
      (uintptr_t)frame->params[plan->error_param_index] %
          plan->function->params[plan->error_param_index].type->pointee->align != 0u)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL,
        plan->function->params[plan->error_param_index].name,
        "Typed-error envelope staging storage is misaligned");

  return DATA_BIND_OK;
}

static DataBindStatus plan_native_init(
    const DataBindNativeOptions *options, const cmeta_data_desc *data,
    void *storage, size_t storage_bytes,
    DataBindBindingPlanDiagnostic *diagnostic,
    const char *schema_field, const char *function_param) {
  DataBindNativeDiagnostic native = DATA_BIND_NATIVE_DIAGNOSTIC_INIT;
  DataBindStatus status;

  if (data == NULL || data->storage_type == NULL || storage == NULL)
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_SCHEMA,
                          schema_field, function_param,
                          "Native staging descriptor/storage is incomplete");

  status = data_bind_native_init(options, data, storage, storage_bytes, &native);
  if (status != DATA_BIND_OK)
    return plan_diag_fail(
        diagnostic, status, schema_field, function_param, "%s",
        native.error.message[0] != '\0'
            ? native.error.message
            : "Native staging initialization failed");
  return DATA_BIND_OK;
}

static void plan_native_clear_noexcept(
    const DataBindNativeOptions *options, const cmeta_data_desc *data,
    void *storage, size_t storage_bytes) {
  DataBindNativeDiagnostic native = DATA_BIND_NATIVE_DIAGNOSTIC_INIT;
  if (data == NULL || storage == NULL) return;
  (void)data_bind_native_clear(options, data, storage, storage_bytes, &native);
}

static void *plan_ingress_destination(
    const DataBindBindingPlan *plan, const DataBindBindingPlanEntry *entry,
    DataBindBindingCallFrame *frame, size_t *out_bytes) {
  unsigned char *base = NULL;
  size_t bytes = 0u;

  if (plan->has_request_root_param &&
      entry->function_param_index == plan->request_root_param) {
    base = (unsigned char *)frame->request;
    bytes = frame->request_bytes;
  } else if (entry->function_param_index < frame->param_count &&
             frame->params != NULL && frame->param_bytes != NULL) {
    base = (unsigned char *)frame->params[entry->function_param_index];
    bytes = frame->param_bytes[entry->function_param_index];
  }

  if (base == NULL || bytes < entry->native_offset ||
      entry->data == NULL || entry->data->storage_type == NULL ||
      bytes - entry->native_offset < entry->data->storage_type->size)
    return NULL;

  if (out_bytes != NULL)
    *out_bytes = entry->data->storage_type->size;
  return base + entry->native_offset;
}

static const void *plan_ingress_source(
    const DataBindBindingPlan *plan, const DataBindBindingPlanEntry *entry,
    const DataBindBindingCallFrame *frame, size_t *out_bytes) {
  const unsigned char *base = NULL;
  size_t bytes = 0u;

  if (plan->has_request_root_param &&
      entry->function_param_index == plan->request_root_param) {
    base = (const unsigned char *)frame->request;
    bytes = frame->request_bytes;
  } else if (entry->function_param_index < frame->param_count &&
             frame->params != NULL && frame->param_bytes != NULL) {
    base = (const unsigned char *)frame->params[entry->function_param_index];
    bytes = frame->param_bytes[entry->function_param_index];
  }

  if (base == NULL || bytes < entry->native_offset ||
      entry->data == NULL || entry->data->storage_type == NULL ||
      bytes - entry->native_offset < entry->data->storage_type->size)
    return NULL;

  if (out_bytes != NULL) *out_bytes = entry->data->storage_type->size;
  return base + entry->native_offset;
}

static void *plan_response_destination(
    const DataBindBindingPlan *plan, const DataBindBindingPlanEntry *entry,
    DataBindBindingCallFrame *frame, size_t *out_bytes) {
  unsigned char *base = NULL;
  size_t bytes = 0u;

  if (entry->target_is_return) {
    base = (unsigned char *)frame->return_value;
    bytes = frame->return_bytes;
  } else if (entry->function_param_index < frame->param_count &&
             frame->params != NULL && frame->param_bytes != NULL) {
    base = (unsigned char *)frame->params[entry->function_param_index];
    bytes = frame->param_bytes[entry->function_param_index];
  }

  (void)plan;
  if (base == NULL || bytes < entry->native_offset ||
      entry->data == NULL || entry->data->storage_type == NULL ||
      bytes - entry->native_offset < entry->data->storage_type->size)
    return NULL;

  if (out_bytes != NULL) *out_bytes = entry->data->storage_type->size;
  return base + entry->native_offset;
}

static const void *plan_egress_source(
    const DataBindBindingPlan *plan, const DataBindBindingPlanEntry *entry,
    const DataBindBindingCallFrame *frame, size_t *out_bytes) {
  const unsigned char *base = NULL;
  size_t bytes = 0u;

  if (entry->target_is_return) {
    base = (const unsigned char *)frame->return_value;
    bytes = frame->return_bytes;
  } else if (entry->function_param_index < frame->param_count &&
             frame->params != NULL && frame->param_bytes != NULL) {
    base = (const unsigned char *)frame->params[entry->function_param_index];
    bytes = frame->param_bytes[entry->function_param_index];
  }

  (void)plan;
  if (base == NULL || bytes < entry->native_offset ||
      entry->data == NULL || entry->data->storage_type == NULL ||
      bytes - entry->native_offset < entry->data->storage_type->size)
    return NULL;

  if (out_bytes != NULL)
    *out_bytes = entry->data->storage_type->size;
  return base + entry->native_offset;
}

static DataBindStatus plan_validate_ingress_value(
    const DataBindBindingPlan *plan,
    const DataBindBindingPlanEntryOwned *owned,
    const void *destination,
    DataBindBindingPlanDiagnostic *diagnostic) {
  DataBindError error = DATA_BIND_ERROR_INIT;
  DataBindStatus status;

  if (plan == NULL || owned == NULL || destination == NULL)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
        "Invalid native validation runtime arguments");
  if (plan->request_message == NULL)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_RUNTIME, owned->view.schema_field,
        owned->view.function_param,
        "Ingress validation binding has no MessagePlan");

  status = data_bind_message_plan_internal_validate_field(
      plan->request_message, owned->view.schema_field, destination, &error);
  if (status != DATA_BIND_OK)
    return plan_runtime_fail_error(
        diagnostic, status, &owned->view, &error,
        "Native input validation failed");
  return DATA_BIND_OK;
}

static unsigned char *plan_response_state_base(
    const DataBindBindingPlanEntry *entry,
    DataBindBindingCallFrame *frame) {
  if (entry == NULL || frame == NULL) return NULL;
  if (entry->target_is_return)
    return (unsigned char *)frame->return_value;
  if (entry->function_param_index < frame->param_count &&
      frame->params != NULL)
    return (unsigned char *)frame->params[entry->function_param_index];
  return NULL;
}

static void plan_reset_response_state(
    const DataBindBindingPlan *plan, DataBindBindingCallFrame *frame) {
  size_t i;
  if (plan == NULL || frame == NULL) return;
  for (i = 0u; i < plan->egress_count; ++i) {
    const DataBindBindingPlanEntry *entry = &plan->egress[i].view;
    unsigned char *base = plan_response_state_base(entry, frame);
    if (base == NULL) continue;
    if (entry->has_presence)
      base[entry->presence_offset] &=
          (unsigned char)~(1u << entry->presence_bit);
    if (entry->has_null)
      base[entry->null_offset] &=
          (unsigned char)~(1u << entry->null_bit);
  }
}

static void plan_reset_request_state(
    const DataBindBindingPlan *plan, DataBindBindingCallFrame *frame) {
  size_t i;
  if (!plan->has_request_root_param || frame->request == NULL) return;
  for (i = 0u; i < plan->ingress_count; ++i) {
    const DataBindBindingPlanEntry *entry = &plan->ingress[i].view;
    if (entry->has_presence) {
      unsigned char *presence =
          (unsigned char *)frame->request + entry->presence_offset;
      *presence &=
          (unsigned char)~(1u << entry->presence_bit);
    }
    if (entry->has_null) {
      unsigned char *nulls =
          (unsigned char *)frame->request + entry->null_offset;
      *nulls &= (unsigned char)~(1u << entry->null_bit);
    }
  }
}

static void plan_cleanup_inputs(
    const DataBindBindingPlan *plan,
    const DataBindNativeOptions *options,
    DataBindBindingCallFrame *frame,
    size_t initialized_params,
    int request_initialized) {
  size_t i = initialized_params;

  while (i != 0u) {
    --i;
    if (plan->param_data[i] != NULL &&
        frame->params != NULL && frame->param_bytes != NULL)
      plan_native_clear_noexcept(
          options, plan->param_data[i], frame->params[i],
          frame->param_bytes[i]);
  }

  if (request_initialized) {
    plan_native_clear_noexcept(
        options, plan->request->data, frame->request, frame->request_bytes);
    plan_reset_request_state(plan, frame);
  }
}

int data_bind_binding_call_is_live(
    const DataBindBindingCallLifetime *lifetime) {
  return lifetime != NULL && lifetime->size >= sizeof(*lifetime) &&
         lifetime->plan != NULL && lifetime->frame != NULL;
}

static DataBindStatus plan_decode_value(
    const DataBindNativeOptions *native_options,
    DataBindNativeDecodeUsage *usage,
    const DataBindBindingPlanEntryOwned *owned,
    cserde_reader *reader,
    void *destination,
    size_t destination_bytes,
    DataBindBindingPlanDiagnostic *diagnostic) {
  const DataBindBindingPlanEntry *entry = owned != NULL ? &owned->view : NULL;
  DataBindNativeOptions field_options;
  DataBindNativeDecodeUsage field_usage = {0u, 0u};
  DataBindNativeDiagnostic native = DATA_BIND_NATIVE_DIAGNOSTIC_INIT;
  DataBindStatus status;

  if (native_options == NULL || usage == NULL || entry == NULL ||
      reader == NULL || destination == NULL)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG,
        entry != NULL ? entry->schema_field : NULL,
        entry != NULL ? entry->function_param : NULL,
        "Invalid BindingPlan decode arguments");
  if (usage->items > native_options->max_items ||
      usage->owned_bytes > native_options->max_owned_bytes)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_LIMIT,
        entry->schema_field, entry->function_param,
        "BindingPlan native budget accounting is inconsistent");

  field_options = *native_options;
  field_options.max_items = native_options->max_items - usage->items;
  field_options.max_owned_bytes =
      native_options->max_owned_bytes - usage->owned_bytes;
  if (field_options.max_items == 0u)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_LIMIT,
        entry->schema_field, entry->function_param,
        "BindingPlan native item budget is exhausted");

  status = data_bind_native_plan_decode_usage(
      owned->native_plan, &field_options, reader, destination, destination_bytes,
      &field_usage, &native);
  if (status != DATA_BIND_OK)
    return plan_diag_fail(
        diagnostic, status, entry->schema_field, entry->function_param,
        "%s", native.error.message[0] != '\0'
                  ? native.error.message
                  : "BindingPlan native decode failed");

  if (field_usage.items > field_options.max_items ||
      field_usage.owned_bytes > field_options.max_owned_bytes)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_RUNTIME,
        entry->schema_field, entry->function_param,
        "BindingPlan native usage exceeded admitted aggregate budget");
  usage->items += field_usage.items;
  usage->owned_bytes += field_usage.owned_bytes;
  return DATA_BIND_OK;
}

DataBindStatus data_bind_binding_plan_bind_inputs(
    const DataBindBindingPlan *plan,
    const DataBindBindingProvider *provider,
    const DataBindNativeOptions *native_options,
    DataBindBindingCallFrame *frame,
    DataBindBindingPlanDiagnostic *diagnostic) {
  size_t i;
  size_t initialized_params = 0u;
  int request_initialized = 0;
  DataBindStatus status;
  DataBindNativeDecodeUsage usage = {0u, 0u};

  if (!plan_diag_header_valid(diagnostic)) return DATA_BIND_ERR_INVALID_ARG;
  plan_diag_clear(diagnostic);

  if (plan == NULL || native_options == NULL || frame == NULL)
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
                          "Invalid BindingPlan ingress arguments");

  if (plan->ingress_count != 0u && !plan_provider_valid_for_input(provider))
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
                          "Invalid BindingPlan input provider");

  status = plan_frame_preflight(plan, frame, diagnostic);
  if (status != DATA_BIND_OK) return status;

  if (plan->has_request_root_param) {
    status = plan_native_init(
        native_options, plan->request->data, frame->request,
        frame->request_bytes, diagnostic, NULL,
        plan->function->params[plan->request_root_param].name);
    if (status != DATA_BIND_OK) return status;
    request_initialized = 1;
    plan_reset_request_state(plan, frame);
  }

  for (i = 0u; i < plan->param_count; ++i) {
    if (plan->param_data[i] != NULL) {
      status = plan_native_init(
          native_options, plan->param_data[i], frame->params[i],
          frame->param_bytes[i], diagnostic, NULL,
          plan->function->params[i].name);
      if (status != DATA_BIND_OK) {
        plan_cleanup_inputs(
            plan, native_options, frame, i, request_initialized);
        return status;
      }
    }
    initialized_params = i + 1u;
  }

  for (i = 0u; i < plan->ingress_count; ++i) {
    const DataBindBindingPlanEntryOwned *owned = &plan->ingress[i];
    const DataBindBindingPlanEntry *entry = &owned->view;
    cserde_reader reader = {0};
    PlanDefaultReaderContext default_context = {0};
    DataBindError error = DATA_BIND_ERROR_INIT;
    void *destination;
    size_t destination_bytes = 0u;
    DataBindBindingValueState input_state = DATA_BIND_VALUE_STATE_ABSENT;

    destination =
        plan_ingress_destination(plan, entry, frame, &destination_bytes);
    if (destination == NULL) {
      status = plan_diag_fail(
          diagnostic, DATA_BIND_ERR_INVALID_ARG,
          entry->schema_field, entry->function_param,
          "Compiled ingress entry has no native staging destination");
      goto fail;
    }

    status = provider->open_input(
        provider->context, entry, &reader, &input_state, &error);
    if (status != DATA_BIND_OK) {
      status = plan_runtime_fail_error(
          diagnostic, status, entry, &error, "Input provider failed");
      goto fail;
    }
    if (input_state < DATA_BIND_VALUE_STATE_ABSENT ||
        input_state > DATA_BIND_VALUE_STATE_NULL) {
      status = plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA,
          entry->schema_field, entry->function_param,
          "Input provider returned an invalid logical value state");
      goto fail;
    }

    if (input_state == DATA_BIND_VALUE_STATE_ABSENT) {
      const cserde_token *default_token =
          data_bind_message_plan_internal_default_token(
              plan->request_message, entry->schema_field);
      if (default_token != NULL) {
        default_context.token = default_token;
        if (cserde_reader_init(
                &reader, &PLAN_DEFAULT_READER_OPS,
                &default_context) != CSERDE_OK) {
          status = plan_diag_fail(
              diagnostic, DATA_BIND_ERR_RUNTIME,
              entry->schema_field, entry->function_param,
              "Could not initialize compiled default reader");
          goto fail;
        }
        input_state = DATA_BIND_VALUE_STATE_VALUE;
      } else if (!entry->required) {
        continue;
      } else {
        status = plan_diag_fail(
            diagnostic, DATA_BIND_ERR_TYPE_NOT_FOUND,
            entry->schema_field, entry->function_param,
            "Required logical input is absent");
        goto fail;
      }
    }

    if (input_state == DATA_BIND_VALUE_STATE_NULL) {
      if (!entry->nullable || !entry->has_null) {
        status = plan_diag_fail(
            diagnostic, DATA_BIND_ERR_TYPE_MISMATCH,
            entry->schema_field, entry->function_param,
            "Explicit NULL is not admitted by the DataBind contract");
        goto fail;
      }
      if (entry->has_presence) {
        unsigned char *presence =
            (unsigned char *)frame->request + entry->presence_offset;
        *presence |= (unsigned char)(1u << entry->presence_bit);
      }
      {
        unsigned char *nulls =
            (unsigned char *)frame->request + entry->null_offset;
        *nulls |= (unsigned char)(1u << entry->null_bit);
      }
      continue;
    }

    status = plan_decode_value(
        native_options, &usage, owned, &reader, destination,
        destination_bytes, diagnostic);
    if (status != DATA_BIND_OK) goto fail;

    status = plan_validate_ingress_value(
        plan, owned, destination, diagnostic);
    if (status != DATA_BIND_OK) goto fail;

    if (entry->has_presence &&
        input_state == DATA_BIND_VALUE_STATE_VALUE) {
      unsigned char *presence =
          (unsigned char *)frame->request + entry->presence_offset;
      *presence |= (unsigned char)(1u << entry->presence_bit);
    }
    if (entry->has_null) {
      unsigned char *nulls =
          (unsigned char *)frame->request + entry->null_offset;
      *nulls &= (unsigned char)~(1u << entry->null_bit);
    }
  }

  plan_diag_clear(diagnostic);
  return DATA_BIND_OK;

fail:
  plan_cleanup_inputs(
      plan, native_options, frame, initialized_params, request_initialized);
  return status;
}

DataBindStatus data_bind_binding_plan_bind_call(
    const DataBindBindingPlan *plan,
    const DataBindBindingProvider *provider,
    const DataBindNativeOptions *native_options,
    DataBindBindingCallFrame *frame,
    DataBindBindingCallLifetime *lifetime,
    DataBindBindingPlanDiagnostic *diagnostic) {
  DataBindStatus status;

  if (!plan_diag_header_valid(diagnostic)) return DATA_BIND_ERR_INVALID_ARG;
  plan_diag_clear(diagnostic);
  if (lifetime == NULL || lifetime->size < sizeof(*lifetime) ||
      lifetime->plan != NULL || lifetime->frame != NULL || native_options == NULL)
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
                          "Binding requires an empty initialized call lifetime");
  status = plan_frame_preflight(plan, frame, diagnostic);
  if (status != DATA_BIND_OK) return status;
  if (plan->ingress_count != 0u && !plan_provider_valid_for_input(provider))
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
                          "Invalid BindingPlan input provider");

  if (plan->has_error_param)
    memset(frame->params[plan->error_param_index], 0,
           plan->error_envelope_bytes);
  if (plan->response_uses_return) {
    status = plan_native_init(
        native_options, plan->response->data, frame->return_value,
        frame->return_bytes, diagnostic, NULL, NULL);
    if (status != DATA_BIND_OK) return status;
  }
  status = data_bind_binding_plan_bind_inputs(
      plan, provider, native_options, frame, diagnostic);
  if (status != DATA_BIND_OK) {
    if (plan->response_uses_return)
      plan_native_clear_noexcept(native_options, plan->response->data,
                                 frame->return_value, frame->return_bytes);
    plan_reset_response_state(plan, frame);
    return status;
  }
  plan_reset_response_state(plan, frame);
  lifetime->plan = plan;
  lifetime->frame = frame;
  return DATA_BIND_OK;
}

static DataBindStatus plan_request_frame_preflight(
    const DataBindBindingPlan *plan,
    const DataBindBindingCallFrame *frame,
    DataBindBindingPlanDiagnostic *diagnostic) {
  size_t i;

  if (plan == NULL || frame == NULL || frame->size < sizeof(*frame))
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
        "Invalid BindingPlan client request frame");
  if (frame->param_count < plan->param_count)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
        "Client request frame exposes too few function parameters");

  if (plan->has_request_root_param) {
    size_t required = plan->request->data->storage_type->size;
    if (frame->request == NULL || frame->request_bytes < required)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL,
          plan->function->params[plan->request_root_param].name,
          "Client request root storage is missing or too small");
  }

  for (i = 0u; i < plan->param_count; ++i) {
    const cmeta_data_desc *data = plan->param_data[i];
    if (!plan->param_ingress[i] || data == NULL) continue;
    if (frame->params == NULL || frame->param_bytes == NULL ||
        frame->params[i] == NULL || data->storage_type == NULL ||
        frame->param_bytes[i] < data->storage_type->size)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL,
          plan->function->params[i].name,
          "Client request parameter '%s' storage is missing or too small",
          plan->function->params[i].name);
  }
  return DATA_BIND_OK;
}

static DataBindStatus plan_request_value(
    const DataBindBindingPlan *plan,
    const DataBindBindingPlanEntryOwned *owned,
    const DataBindBindingCallFrame *frame,
    DataBindBindingValueState *out_state,
    const void **out_source,
    size_t *out_source_bytes,
    DataBindBindingPlanDiagnostic *diagnostic) {
  const DataBindBindingPlanEntry *entry;
  const unsigned char *state_base = NULL;
  const void *source = NULL;
  size_t source_bytes = 0u;
  int present = 1;
  int is_null = 0;
  DataBindBindingValueState state = DATA_BIND_VALUE_STATE_VALUE;

  if (plan == NULL || owned == NULL || frame == NULL ||
      out_state == NULL || out_source == NULL || out_source_bytes == NULL)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
        "Invalid client request value classification arguments");

  entry = &owned->view;
  if (entry->has_presence || entry->has_null) {
    if (plan->has_request_root_param &&
        entry->function_param_index == plan->request_root_param)
      state_base = (const unsigned char *)frame->request;
    else if (entry->function_param_index < frame->param_count &&
             frame->params != NULL)
      state_base =
          (const unsigned char *)frame->params[entry->function_param_index];
    if (state_base == NULL)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_INVALID_ARG,
          entry->schema_field, entry->function_param,
          "Client request DataBind state storage is unavailable");
  }

  if (entry->has_presence)
    present = (state_base[entry->presence_offset] &
               (unsigned char)(1u << entry->presence_bit)) != 0u;
  if (entry->has_null)
    is_null = (state_base[entry->null_offset] &
               (unsigned char)(1u << entry->null_bit)) != 0u;

  if (!present) {
    if (is_null)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA,
          entry->schema_field, entry->function_param,
          "Client request state has NULL set while presence is ABSENT");
    if (entry->required)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_TYPE_NOT_FOUND,
          entry->schema_field, entry->function_param,
          "Required client request field is absent");
    state = DATA_BIND_VALUE_STATE_ABSENT;
  } else if (is_null) {
    if (!entry->nullable)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA,
          entry->schema_field, entry->function_param,
          "Client request state is NULL for a non-null field");
    state = DATA_BIND_VALUE_STATE_NULL;
  } else {
    source = plan_ingress_source(plan, entry, frame, &source_bytes);
    if (source == NULL)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_INVALID_ARG,
          entry->schema_field, entry->function_param,
          "Compiled ingress entry has no native client source");
  }

  *out_state = state;
  *out_source = source;
  *out_source_bytes = source_bytes;
  return DATA_BIND_OK;
}

DataBindStatus data_bind_binding_plan_write_inputs(
    const DataBindBindingPlan *plan,
    const DataBindBindingProvider *provider,
    const DataBindBindingCallFrame *frame,
    DataBindBindingPlanDiagnostic *diagnostic) {
  DataBindError error = DATA_BIND_ERROR_INIT;
  DataBindStatus status;
  size_t i;

  if (!plan_diag_header_valid(diagnostic)) return DATA_BIND_ERR_INVALID_ARG;
  plan_diag_clear(diagnostic);
  if (plan == NULL || frame == NULL)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
        "Invalid BindingPlan client request arguments");
  if (plan->ingress_count != 0u && !plan_provider_valid_for_output(provider))
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
        "Invalid BindingPlan client request output provider");

  status = plan_request_frame_preflight(plan, frame, diagnostic);
  if (status != DATA_BIND_OK) return status;
  if (plan->ingress_count == 0u) return DATA_BIND_OK;

  /* Validate the complete request state before publication begins. */
  for (i = 0u; i < plan->ingress_count; ++i) {
    const DataBindBindingPlanEntryOwned *owned = &plan->ingress[i];
    DataBindBindingValueState state;
    const void *source = NULL;
    size_t source_bytes = 0u;

    status = plan_request_value(
        plan, owned, frame, &state, &source, &source_bytes, diagnostic);
    if (status != DATA_BIND_OK) return status;
    (void)source_bytes;
    if (state == DATA_BIND_VALUE_STATE_VALUE) {
      status = plan_validate_ingress_value(plan, owned, source, diagnostic);
      if (status != DATA_BIND_OK) return status;
    }
  }

  status = provider->begin_output(provider->context, &error);
  if (status != DATA_BIND_OK)
    return plan_runtime_fail_error(
        diagnostic, status, NULL, &error,
        "Client request output transaction could not begin");

  for (i = 0u; i < plan->ingress_count; ++i) {
    const DataBindBindingPlanEntryOwned *owned = &plan->ingress[i];
    const DataBindBindingPlanEntry *entry = &owned->view;
    DataBindBindingValueState state;
    const void *source = NULL;
    size_t source_bytes = 0u;

    status = plan_request_value(
        plan, owned, frame, &state, &source, &source_bytes, diagnostic);
    if (status != DATA_BIND_OK) {
      provider->abort_output(provider->context);
      return status;
    }

    error = (DataBindError)DATA_BIND_ERROR_INIT;
    status = provider->write_output(
        provider->context, entry, state, source, source_bytes, &error);
    if (status != DATA_BIND_OK) {
      provider->abort_output(provider->context);
      return plan_runtime_fail_error(
          diagnostic, status, entry, &error,
          "Client request output provider write failed");
    }
  }

  error = (DataBindError)DATA_BIND_ERROR_INIT;
  status = provider->commit_output(provider->context, &error);
  if (status != DATA_BIND_OK) {
    provider->abort_output(provider->context);
    return plan_runtime_fail_error(
        diagnostic, status, NULL, &error,
        "Client request output transaction commit failed");
  }

  plan_diag_clear(diagnostic);
  return DATA_BIND_OK;
}


static DataBindStatus plan_egress_value(
    const DataBindBindingPlan *plan,
    const DataBindBindingPlanEntryOwned *owned,
    const DataBindBindingCallFrame *frame,
    DataBindBindingValueState *out_state,
    const void **out_source,
    size_t *out_source_bytes,
    DataBindBindingPlanDiagnostic *diagnostic) {
  const DataBindBindingPlanEntry *entry;
  const unsigned char *state_base = NULL;
  const void *source = NULL;
  size_t source_bytes = 0u;
  int present = 1;
  int is_null = 0;
  DataBindBindingValueState state = DATA_BIND_VALUE_STATE_VALUE;

  if (plan == NULL || owned == NULL || frame == NULL ||
      out_state == NULL || out_source == NULL || out_source_bytes == NULL)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
        "Invalid egress value classification arguments");

  entry = &owned->view;
  if (entry->has_presence || entry->has_null) {
    if (entry->target_is_return) {
      state_base = (const unsigned char *)frame->return_value;
    } else if (entry->function_param_index < frame->param_count &&
               frame->params != NULL) {
      state_base =
          (const unsigned char *)frame->params[entry->function_param_index];
    }
    if (state_base == NULL)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_INVALID_ARG,
          entry->schema_field, entry->function_param,
          "Output DataBind state storage is unavailable");
  }

  if (entry->has_presence)
    present = (state_base[entry->presence_offset] &
               (unsigned char)(1u << entry->presence_bit)) != 0u;
  if (entry->has_null)
    is_null = (state_base[entry->null_offset] &
               (unsigned char)(1u << entry->null_bit)) != 0u;

  if (!present) {
    if (is_null)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA,
          entry->schema_field, entry->function_param,
          "Native output state has NULL set while presence is ABSENT");
    state = DATA_BIND_VALUE_STATE_ABSENT;
  } else if (is_null) {
    if (!entry->nullable)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA,
          entry->schema_field, entry->function_param,
          "Native output state is NULL for a non-null DataBind field");
    state = DATA_BIND_VALUE_STATE_NULL;
  } else {
    source = plan_egress_source(plan, entry, frame, &source_bytes);
    if (source == NULL)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_INVALID_ARG,
          entry->schema_field, entry->function_param,
          "Compiled egress entry has no native source");
  }

  *out_state = state;
  *out_source = source;
  *out_source_bytes = source_bytes;
  return DATA_BIND_OK;
}

static DataBindStatus plan_validate_egress_value(
    const DataBindBindingPlan *plan,
    const DataBindBindingPlanEntryOwned *owned,
    const void *source,
    DataBindBindingPlanDiagnostic *diagnostic) {
  DataBindError error = DATA_BIND_ERROR_INIT;
  DataBindStatus status;

  if (plan == NULL || owned == NULL || source == NULL)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
        "Invalid response validation runtime arguments");
  if (plan->response_message == NULL)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_RUNTIME, owned->view.schema_field,
        owned->view.function_param,
        "Egress validation binding has no MessagePlan");

  status = data_bind_message_plan_internal_validate_field(
      plan->response_message, owned->view.schema_field, source, &error);
  if (status != DATA_BIND_OK)
    return plan_runtime_fail_error(
        diagnostic, status, &owned->view, &error,
        "Native response validation failed");
  return DATA_BIND_OK;
}

static DataBindStatus plan_write_response_outputs(
    const DataBindBindingPlan *plan,
    const DataBindBindingProvider *provider,
    const DataBindBindingCallFrame *frame,
    DataBindBindingPlanDiagnostic *diagnostic) {
  DataBindError error = DATA_BIND_ERROR_INIT;
  DataBindStatus status;
  size_t i;

  if (!plan_diag_header_valid(diagnostic)) return DATA_BIND_ERR_INVALID_ARG;
  plan_diag_clear(diagnostic);

  if (plan == NULL || frame == NULL)
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
                          "Invalid BindingPlan output arguments");

  if (plan->egress_count != 0u && !plan_provider_valid_for_output(provider))
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
                          "Invalid BindingPlan output provider");

  status = plan_frame_preflight(plan, frame, diagnostic);
  if (status != DATA_BIND_OK) return status;
  if (plan->egress_count == 0u) return DATA_BIND_OK;

  /*
   * Validate the complete native response before the provider observes any
   * output transaction. ABSENT/NULL skip value constraints; only VALUE executes
   * the compiled canonical ValidationPlan.
   */
  for (i = 0u; i < plan->egress_count; ++i) {
    const DataBindBindingPlanEntryOwned *owned = &plan->egress[i];
    DataBindBindingValueState output_state = DATA_BIND_VALUE_STATE_VALUE;
    const void *source = NULL;
    size_t source_bytes = 0u;

    status = plan_egress_value(
        plan, owned, frame, &output_state, &source, &source_bytes, diagnostic);
    if (status != DATA_BIND_OK) return status;
    (void)source_bytes;

    if (output_state == DATA_BIND_VALUE_STATE_VALUE) {
      status = plan_validate_egress_value(
          plan, owned, source, diagnostic);
      if (status != DATA_BIND_OK) return status;
    }
  }

  status = provider->begin_output(provider->context, &error);
  if (status != DATA_BIND_OK)
    return plan_runtime_fail_error(
        diagnostic, status, NULL, &error,
        "Output transaction could not begin");

  for (i = 0u; i < plan->egress_count; ++i) {
    const DataBindBindingPlanEntryOwned *owned = &plan->egress[i];
    const DataBindBindingPlanEntry *entry = &owned->view;
    const void *source = NULL;
    size_t source_bytes = 0u;
    DataBindBindingValueState output_state = DATA_BIND_VALUE_STATE_VALUE;

    status = plan_egress_value(
        plan, owned, frame, &output_state, &source, &source_bytes, diagnostic);
    if (status != DATA_BIND_OK) {
      provider->abort_output(provider->context);
      return status;
    }

    error = (DataBindError)DATA_BIND_ERROR_INIT;
    status = provider->write_output(
        provider->context, entry, output_state, source, source_bytes, &error);
    if (status != DATA_BIND_OK) {
      provider->abort_output(provider->context);
      return plan_runtime_fail_error(
          diagnostic, status, entry, &error, "Output provider write failed");
    }
  }

  error = (DataBindError)DATA_BIND_ERROR_INIT;
  status = provider->commit_output(provider->context, &error);
  if (status != DATA_BIND_OK) {
    provider->abort_output(provider->context);
    return plan_runtime_fail_error(
        diagnostic, status, NULL, &error,
        "Output transaction commit failed");
  }

  plan_diag_clear(diagnostic);
  return DATA_BIND_OK;
}

static DataBindStatus plan_client_response_preflight(
    const DataBindBindingPlan *plan,
    const DataBindBindingCallFrame *frame,
    DataBindBindingPlanDiagnostic *diagnostic) {
  size_t i;

  if (plan == NULL || frame == NULL || frame->size < sizeof(*frame))
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
        "Invalid BindingPlan client response frame");
  if (frame->param_count < plan->param_count)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
        "Client response frame exposes too few function parameters");

  if (plan->response_uses_return) {
    size_t required = plan->response->data->storage_type->size;
    if (frame->return_value == NULL || frame->return_bytes < required)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
          "Client return-value staging storage is missing or too small");
    return DATA_BIND_OK;
  }

  if (plan->has_response_root_param) {
    size_t index = plan->response_root_param;
    size_t required = plan->response->data->storage_type->size;
    if (frame->params == NULL || frame->param_bytes == NULL ||
        frame->params[index] == NULL || frame->param_bytes[index] < required)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL,
          plan->function->params[index].name,
          "Client response root staging storage is missing or too small");
    return DATA_BIND_OK;
  }

  for (i = 0u; i < plan->param_count; ++i) {
    const cmeta_data_desc *data = plan->param_data[i];
    if (!plan->param_egress[i] || data == NULL ||
        (plan->has_error_param && i == plan->error_param_index))
      continue;
    if (frame->params == NULL || frame->param_bytes == NULL ||
        frame->params[i] == NULL || data->storage_type == NULL ||
        frame->param_bytes[i] < data->storage_type->size)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL,
          plan->function->params[i].name,
          "Client response parameter '%s' storage is missing or too small",
          plan->function->params[i].name);
  }
  return DATA_BIND_OK;
}

static DataBindStatus plan_client_response_init(
    const DataBindBindingPlan *plan,
    const DataBindNativeOptions *options,
    DataBindBindingCallFrame *frame,
    size_t *out_initialized_param_limit,
    int *out_root_initialized,
    DataBindBindingPlanDiagnostic *diagnostic) {
  DataBindStatus status;
  size_t i;

  *out_initialized_param_limit = 0u;
  *out_root_initialized = 0;

  if (plan->response_uses_return) {
    status = plan_native_init(
        options, plan->response->data, frame->return_value,
        frame->return_bytes, diagnostic, NULL, NULL);
    if (status != DATA_BIND_OK) return status;
    *out_root_initialized = 1;
    plan_reset_response_state(plan, frame);
    return DATA_BIND_OK;
  }

  if (plan->has_response_root_param) {
    size_t index = plan->response_root_param;
    status = plan_native_init(
        options, plan->response->data, frame->params[index],
        frame->param_bytes[index], diagnostic, NULL,
        plan->function->params[index].name);
    if (status != DATA_BIND_OK) return status;
    *out_root_initialized = 1;
    plan_reset_response_state(plan, frame);
    return DATA_BIND_OK;
  }

  for (i = 0u; i < plan->param_count; ++i) {
    if (!plan->param_egress[i] || plan->param_data[i] == NULL ||
        (plan->has_error_param && i == plan->error_param_index))
      continue;
    status = plan_native_init(
        options, plan->param_data[i], frame->params[i],
        frame->param_bytes[i], diagnostic, NULL,
        plan->function->params[i].name);
    if (status != DATA_BIND_OK) {
      *out_initialized_param_limit = i;
      return status;
    }
    *out_initialized_param_limit = i + 1u;
  }
  return DATA_BIND_OK;
}

static void plan_client_response_cleanup(
    const DataBindBindingPlan *plan,
    const DataBindNativeOptions *options,
    DataBindBindingCallFrame *frame,
    size_t initialized_param_limit,
    int root_initialized) {
  size_t i;

  if (root_initialized) {
    if (plan->response_uses_return)
      plan_native_clear_noexcept(
          options, plan->response->data,
          frame->return_value, frame->return_bytes);
    else if (plan->has_response_root_param)
      plan_native_clear_noexcept(
          options, plan->response->data,
          frame->params[plan->response_root_param],
          frame->param_bytes[plan->response_root_param]);
    plan_reset_response_state(plan, frame);
    return;
  }

  i = initialized_param_limit;
  while (i != 0u) {
    --i;
    if (!plan->param_egress[i] || plan->param_data[i] == NULL ||
        (plan->has_error_param && i == plan->error_param_index))
      continue;
    plan_native_clear_noexcept(
        options, plan->param_data[i], frame->params[i],
        frame->param_bytes[i]);
  }
}

static DataBindStatus plan_client_bind_success(
    const DataBindBindingPlan *plan,
    const DataBindBindingProvider *provider,
    const DataBindNativeOptions *native_options,
    DataBindBindingCallFrame *frame,
    DataBindBindingPlanDiagnostic *diagnostic) {
  DataBindStatus status;
  DataBindNativeDecodeUsage usage = {0u, 0u};
  size_t initialized_param_limit = 0u;
  int root_initialized = 0;
  size_t i;

  if (plan->egress_count != 0u && !plan_provider_valid_for_input(provider))
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
        "Invalid BindingPlan client result input provider");

  status = plan_client_response_preflight(plan, frame, diagnostic);
  if (status != DATA_BIND_OK) return status;
  if (plan->egress_count == 0u) return DATA_BIND_OK;

  status = plan_client_response_init(
      plan, native_options, frame, &initialized_param_limit,
      &root_initialized, diagnostic);
  if (status != DATA_BIND_OK) {
    plan_client_response_cleanup(
        plan, native_options, frame, initialized_param_limit,
        root_initialized);
    return status;
  }

  for (i = 0u; i < plan->egress_count; ++i) {
    const DataBindBindingPlanEntryOwned *owned = &plan->egress[i];
    const DataBindBindingPlanEntry *entry = &owned->view;
    DataBindBindingValueState state = DATA_BIND_VALUE_STATE_ABSENT;
    DataBindError error = DATA_BIND_ERROR_INIT;
    cserde_reader reader = {0};
    void *destination;
    size_t destination_bytes = 0u;
    unsigned char *state_base;

    destination =
        plan_response_destination(plan, entry, frame, &destination_bytes);
    if (destination == NULL) {
      status = plan_diag_fail(
          diagnostic, DATA_BIND_ERR_INVALID_ARG,
          entry->schema_field, entry->function_param,
          "Compiled response entry has no client native destination");
      goto fail;
    }

    status = provider->open_input(
        provider->context, entry, &reader, &state, &error);
    if (status != DATA_BIND_OK) {
      status = plan_runtime_fail_error(
          diagnostic, status, entry, &error,
          "Client result input provider failed");
      goto fail;
    }
    if (state < DATA_BIND_VALUE_STATE_ABSENT ||
        state > DATA_BIND_VALUE_STATE_NULL) {
      status = plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA,
          entry->schema_field, entry->function_param,
          "Client result provider returned an invalid logical value state");
      goto fail;
    }

    state_base = plan_response_state_base(entry, frame);
    if (state == DATA_BIND_VALUE_STATE_ABSENT) {
      if (!entry->has_presence) {
        status = plan_diag_fail(
            diagnostic, DATA_BIND_ERR_TYPE_NOT_FOUND,
            entry->schema_field, entry->function_param,
            "Required client result field is absent");
        goto fail;
      }
      continue;
    }

    if (state == DATA_BIND_VALUE_STATE_NULL) {
      if (!entry->nullable || !entry->has_null) {
        status = plan_diag_fail(
            diagnostic, DATA_BIND_ERR_TYPE_MISMATCH,
            entry->schema_field, entry->function_param,
            "Explicit NULL is not admitted by the client result contract");
        goto fail;
      }
      if (state_base == NULL) {
        status = plan_diag_fail(
            diagnostic, DATA_BIND_ERR_INVALID_ARG,
            entry->schema_field, entry->function_param,
            "Client result DataBind state storage is unavailable");
        goto fail;
      }
      if (entry->has_presence)
        state_base[entry->presence_offset] |=
            (unsigned char)(1u << entry->presence_bit);
      state_base[entry->null_offset] |=
          (unsigned char)(1u << entry->null_bit);
      continue;
    }

    status = plan_decode_value(
        native_options, &usage, owned, &reader,
        destination, destination_bytes, diagnostic);
    if (status != DATA_BIND_OK) goto fail;
    status = plan_validate_egress_value(plan, owned, destination, diagnostic);
    if (status != DATA_BIND_OK) goto fail;

    if (entry->has_presence) {
      if (state_base == NULL) {
        status = plan_diag_fail(
            diagnostic, DATA_BIND_ERR_INVALID_ARG,
            entry->schema_field, entry->function_param,
            "Client result presence storage is unavailable");
        goto fail;
      }
      state_base[entry->presence_offset] |=
          (unsigned char)(1u << entry->presence_bit);
    }
    if (entry->has_null) {
      if (state_base == NULL) {
        status = plan_diag_fail(
            diagnostic, DATA_BIND_ERR_INVALID_ARG,
            entry->schema_field, entry->function_param,
            "Client result null storage is unavailable");
        goto fail;
      }
      state_base[entry->null_offset] &=
          (unsigned char)~(1u << entry->null_bit);
    }
  }

  plan_diag_clear(diagnostic);
  return DATA_BIND_OK;

fail:
  plan_client_response_cleanup(
      plan, native_options, frame, initialized_param_limit, root_initialized);
  return status;
}

DataBindStatus data_bind_binding_plan_write_outputs(
    const DataBindBindingPlan *plan,
    const DataBindBindingProvider *provider,
    const DataBindBindingCallFrame *frame,
    DataBindBindingPlanDiagnostic *diagnostic) {
  if (!plan_diag_header_valid(diagnostic)) return DATA_BIND_ERR_INVALID_ARG;
  plan_diag_clear(diagnostic);
  if (plan != NULL && plan->has_error_param)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL,
        plan->function != NULL && plan->error_param_index < plan->function->param_count
            ? plan->function->params[plan->error_param_index].name
            : NULL,
        "Throws Service outcomes must use data_bind_binding_plan_write_outcome");
  return plan_write_response_outputs(plan, provider, frame, diagnostic);
}


static int plan_outcome_header_valid(const DataBindBindingOutcome *outcome) {
  return outcome == NULL ||
         outcome->size >=
             offsetof(DataBindBindingOutcome, kind) + sizeof(outcome->kind);
}

static void plan_outcome_set(
    DataBindBindingOutcome *outcome, DataBindBindingOutcomeKind kind,
    int native_status, size_t typed_error_index, const char *typed_error) {
  DataBindBindingOutcome value = DATA_BIND_BINDING_OUTCOME_INIT;
  size_t size;
  if (outcome == NULL) return;
  size = plan_out_size(outcome->size, sizeof(*outcome));
  value.size = size;
  value.kind = kind;
  value.native_status = native_status;
  value.typed_error_index = typed_error_index;
  value.typed_error = typed_error;
  memcpy(outcome, &value, size);
}

static DataBindStatus plan_read_typed_error_kind(
    const DataBindBindingPlan *plan, const DataBindBindingCallFrame *frame,
    uint32_t *out_kind, DataBindBindingPlanDiagnostic *diagnostic) {
  const unsigned char *base;
  uint32_t kind = 0u;

  if (out_kind == NULL)
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
                          "Typed-error kind output is required");
  *out_kind = 0u;
  if (!plan->has_error_param) return DATA_BIND_OK;

  if (plan->error_kind_bytes != sizeof(kind) ||
      plan->error_param_index >= frame->param_count ||
      frame->params == NULL || frame->param_bytes == NULL ||
      frame->params[plan->error_param_index] == NULL ||
      frame->param_bytes[plan->error_param_index] <
          plan->error_envelope_bytes)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL,
        plan->function->params[plan->error_param_index].name,
        "Typed-error envelope staging storage is unavailable");

  base = (const unsigned char *)frame->params[plan->error_param_index];
  memcpy(&kind, base + plan->error_kind_offset, sizeof(kind));
  if (kind > plan->error_count)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_SCHEMA, NULL,
        plan->function->params[plan->error_param_index].name,
        "Typed-error kind %u is outside the compiled throws contract",
        (unsigned)kind);

  *out_kind = kind;
  return DATA_BIND_OK;
}

static void plan_call_restore_value(
    const cmeta_data_desc *data, void *storage, const char *param,
    DataBindStatus *result, DataBindBindingPlanDiagnostic *diagnostic) {
  DataBindStatus status = data_bind_native_restore_zero_admitted(data, storage);
  if (status != DATA_BIND_OK && *result == DATA_BIND_OK)
    *result = plan_diag_fail(diagnostic, status, NULL, param,
                            "Native call teardown did not restore semantic zero");
}

DataBindStatus data_bind_binding_call_restore_zero(
    DataBindBindingCallLifetime *lifetime,
    DataBindBindingPlanDiagnostic *diagnostic) {
  const DataBindBindingPlan *plan;
  DataBindBindingCallFrame *frame;
  DataBindStatus status;
  uint32_t kind;
  size_t i;

  if (!plan_diag_header_valid(diagnostic)) return DATA_BIND_ERR_INVALID_ARG;
  plan_diag_clear(diagnostic);
  if (!data_bind_binding_call_is_live(lifetime))
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
                          "Call teardown requires one live binding lifetime");
  plan = lifetime->plan;
  frame = lifetime->frame;
  status = plan_frame_preflight(plan, frame, diagnostic);
  if (status != DATA_BIND_OK) return status;
  status = plan_read_typed_error_kind(plan, frame, &kind, diagnostic);
  if (status != DATA_BIND_OK) return status;

  /* Consume before provider callbacks: teardown must never become reentrant. */
  lifetime->plan = NULL;
  lifetime->frame = NULL;
  if (plan->has_error_param) {
    unsigned char *envelope =
        (unsigned char *)frame->params[plan->error_param_index];
    if (kind != 0u) {
      const DataBindBindingPlanEntry *entry = &plan->errors[kind - 1u].view;
      plan_call_restore_value(
          entry->data, envelope + entry->native_offset,
          plan->function->params[plan->error_param_index].name,
          &status, diagnostic);
    }
    if (status == DATA_BIND_OK)
      memset(envelope, 0, plan->error_envelope_bytes);
  }
  /* O(parameter count + native graph size), no per-field ownership bitmap. */
  i = plan->param_count;
  while (i != 0u) {
    --i;
    if (plan->param_data[i] != NULL)
      plan_call_restore_value(
          plan->param_data[i], frame->params[i],
          plan->function->params[i].name, &status, diagnostic);
  }
  if (plan->has_request_root_param)
    plan_call_restore_value(
        plan->request->data, frame->request,
        plan->function->params[plan->request_root_param].name,
        &status, diagnostic);
  if (plan->response_uses_return)
    plan_call_restore_value(
        plan->response->data, frame->return_value,
        NULL, &status, diagnostic);
  plan_reset_request_state(plan, frame);
  plan_reset_response_state(plan, frame);
  return status;
}

DataBindStatus data_bind_binding_plan_write_outcome(
    const DataBindBindingPlan *plan,
    const DataBindBindingProvider *provider,
    const DataBindBindingCallFrame *frame,
    int native_status,
    DataBindBindingOutcome *outcome,
    DataBindBindingPlanDiagnostic *diagnostic) {
  DataBindError error = DATA_BIND_ERROR_INIT;
  DataBindStatus status;
  uint32_t error_kind = 0u;
  const DataBindBindingPlanEntry *entry;
  const void *source;
  size_t source_bytes = 0u;
  size_t error_index;

  if (!plan_diag_header_valid(diagnostic) ||
      !plan_outcome_header_valid(outcome))
    return DATA_BIND_ERR_INVALID_ARG;
  plan_diag_clear(diagnostic);
  plan_outcome_set(
      outcome, DATA_BIND_BINDING_OUTCOME_NONE, 0, SIZE_MAX, NULL);

  if (plan == NULL || frame == NULL)
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
                          "Invalid BindingPlan outcome arguments");

  status = plan_frame_preflight(plan, frame, diagnostic);
  if (status != DATA_BIND_OK) return status;

  status = plan_read_typed_error_kind(
      plan, frame, &error_kind, diagnostic);
  if (status != DATA_BIND_OK) return status;

  if (native_status != 0) {
    if (error_kind != 0u)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA, NULL,
          plan->has_error_param
              ? plan->function->params[plan->error_param_index].name
              : NULL,
          "Native/business status and typed Service error are both set");
    plan_outcome_set(
        outcome, DATA_BIND_BINDING_OUTCOME_NATIVE_STATUS,
        native_status, SIZE_MAX, NULL);
    plan_diag_clear(diagnostic);
    return DATA_BIND_OK;
  }

  if (error_kind == 0u) {
    status = plan_write_response_outputs(
        plan, provider, frame, diagnostic);
    if (status == DATA_BIND_OK)
      plan_outcome_set(
          outcome, DATA_BIND_BINDING_OUTCOME_SUCCESS, 0, SIZE_MAX, NULL);
    return status;
  }

  if (!plan_provider_valid_for_output(provider))
    return plan_diag_fail(diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
                          "Invalid typed-error output provider");

  error_index = (size_t)error_kind - 1u;
  entry = &plan->errors[error_index].view;
  source = plan_egress_source(plan, entry, frame, &source_bytes);
  if (source == NULL)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG,
        entry->schema_field, entry->function_param,
        "Compiled typed-error entry has no native source");

  if (plan->error_messages == NULL ||
      plan->error_messages[error_index] == NULL)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_RUNTIME,
        entry->schema_field, entry->function_param,
        "Typed-error MessagePlan is unavailable");
  error = (DataBindError)DATA_BIND_ERROR_INIT;
  status = data_bind_message_plan_validate_native(
      plan->error_messages[error_index], source, source_bytes, &error);
  if (status != DATA_BIND_OK)
    return plan_runtime_fail_error(
        diagnostic, status, entry, &error,
        "Typed-error payload validation failed");

  status = provider->begin_output(provider->context, &error);
  if (status != DATA_BIND_OK)
    return plan_runtime_fail_error(
        diagnostic, status, entry, &error,
        "Typed-error output transaction could not begin");

  error = (DataBindError)DATA_BIND_ERROR_INIT;
  status = provider->write_output(
      provider->context, entry, DATA_BIND_VALUE_STATE_VALUE,
      source, source_bytes, &error);
  if (status != DATA_BIND_OK) {
    provider->abort_output(provider->context);
    return plan_runtime_fail_error(
        diagnostic, status, entry, &error,
        "Typed-error output provider write failed");
  }

  error = (DataBindError)DATA_BIND_ERROR_INIT;
  status = provider->commit_output(provider->context, &error);
  if (status != DATA_BIND_OK) {
    provider->abort_output(provider->context);
    return plan_runtime_fail_error(
        diagnostic, status, entry, &error,
        "Typed-error output transaction commit failed");
  }

  plan_outcome_set(
      outcome, DATA_BIND_BINDING_OUTCOME_TYPED_ERROR, 0,
      error_index, entry->schema_field);
  plan_diag_clear(diagnostic);
  return DATA_BIND_OK;
}


DataBindStatus data_bind_binding_plan_bind_outcome(
    const DataBindBindingPlan *plan,
    const DataBindBindingProvider *provider,
    const DataBindNativeOptions *native_options,
    DataBindBindingCallFrame *frame,
    const DataBindBindingOutcome *outcome,
    DataBindBindingPlanDiagnostic *diagnostic) {
  DataBindStatus status;

  if (!plan_diag_header_valid(diagnostic) ||
      !plan_outcome_header_valid(outcome))
    return DATA_BIND_ERR_INVALID_ARG;
  plan_diag_clear(diagnostic);

  if (plan == NULL || native_options == NULL || frame == NULL ||
      outcome == NULL)
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
        "Invalid BindingPlan client outcome arguments");

  switch (outcome->kind) {
  case DATA_BIND_BINDING_OUTCOME_NATIVE_STATUS:
    if (outcome->native_status == 0 ||
        outcome->typed_error_index != SIZE_MAX ||
        outcome->typed_error != NULL)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA, NULL, NULL,
          "Client native-status outcome is internally inconsistent");
    return DATA_BIND_OK;

  case DATA_BIND_BINDING_OUTCOME_SUCCESS:
    if (outcome->native_status != 0 ||
        outcome->typed_error_index != SIZE_MAX ||
        outcome->typed_error != NULL)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA, NULL, NULL,
          "Client success outcome is internally inconsistent");
    return plan_client_bind_success(
        plan, provider, native_options, frame, diagnostic);

  case DATA_BIND_BINDING_OUTCOME_TYPED_ERROR: {
    const DataBindBindingPlanEntry *entry;
    const DataBindNativeTypeBinding *binding;
    DataBindError error = DATA_BIND_ERROR_INIT;
    DataBindNativeDecodeUsage usage = {0u, 0u};
    cserde_reader reader = {0};
    DataBindBindingValueState state = DATA_BIND_VALUE_STATE_ABSENT;
    unsigned char *envelope;
    void *payload;
    size_t payload_bytes;
    uint32_t kind;

    if (!plan->has_error_param ||
        outcome->native_status != 0 ||
        outcome->typed_error_index >= plan->error_count)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA, NULL, NULL,
          "Client typed-error outcome is outside the compiled throws contract");
    entry = &plan->errors[outcome->typed_error_index].view;
    binding = &plan->error_native_bindings[outcome->typed_error_index];
    if (outcome->typed_error != NULL &&
        strcmp(outcome->typed_error, entry->schema_field) != 0)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_SCHEMA,
          entry->schema_field, entry->function_param,
          "Client typed-error identity does not match compiled throws entry");
    if (!plan_provider_valid_for_input(provider))
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_INVALID_ARG,
          entry->schema_field, entry->function_param,
          "Invalid BindingPlan typed-error input provider");
    if (frame->size < sizeof(*frame) ||
        frame->param_count < plan->param_count ||
        frame->params == NULL || frame->param_bytes == NULL ||
        frame->params[plan->error_param_index] == NULL ||
        frame->param_bytes[plan->error_param_index] <
            plan->error_envelope_bytes)
      return plan_diag_fail(
          diagnostic, DATA_BIND_ERR_INVALID_ARG,
          entry->schema_field, entry->function_param,
          "Client typed-error envelope staging storage is unavailable");

    envelope =
        (unsigned char *)frame->params[plan->error_param_index];
    memset(envelope, 0, plan->error_envelope_bytes);
    payload = envelope + entry->native_offset;
    payload_bytes = entry->data->storage_type->size;

    status = plan_native_init(
        native_options, binding->data, payload, payload_bytes,
        diagnostic, entry->schema_field, entry->function_param);
    if (status != DATA_BIND_OK) {
      memset(envelope, 0, plan->error_envelope_bytes);
      return status;
    }

    status = provider->open_input(
        provider->context, entry, &reader, &state, &error);
    if (status != DATA_BIND_OK) {
      status = plan_runtime_fail_error(
          diagnostic, status, entry, &error,
          "Client typed-error input provider failed");
      goto typed_error_fail;
    }
    if (state != DATA_BIND_VALUE_STATE_VALUE) {
      status = plan_diag_fail(
          diagnostic, DATA_BIND_ERR_TYPE_MISMATCH,
          entry->schema_field, entry->function_param,
          "Typed Service error payload must be a VALUE");
      goto typed_error_fail;
    }

    status = plan_decode_value(
        native_options, &usage, &plan->errors[outcome->typed_error_index], &reader,
        payload, payload_bytes, diagnostic);
    if (status != DATA_BIND_OK) goto typed_error_fail;

    error = (DataBindError)DATA_BIND_ERROR_INIT;
    status = data_bind_message_plan_validate_native(
        plan->error_messages[outcome->typed_error_index],
        payload, payload_bytes, &error);
    if (status != DATA_BIND_OK) {
      status = plan_runtime_fail_error(
          diagnostic, status, entry, &error,
          "Client typed-error payload validation failed");
      goto typed_error_fail;
    }

    kind = (uint32_t)(outcome->typed_error_index + 1u);
    memcpy(envelope + plan->error_kind_offset, &kind, sizeof(kind));
    plan_diag_clear(diagnostic);
    return DATA_BIND_OK;

typed_error_fail:
    plan_native_clear_noexcept(
        native_options, binding->data, payload, payload_bytes);
    memset(envelope, 0, plan->error_envelope_bytes);
    return status;
  }

  default:
    return plan_diag_fail(
        diagnostic, DATA_BIND_ERR_INVALID_ARG, NULL, NULL,
        "Client outcome kind is not executable");
  }
}
