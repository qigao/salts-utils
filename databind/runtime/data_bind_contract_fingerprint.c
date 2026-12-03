#include "data_bind_contract_fingerprint.h"
#include "databind_monocypher_namespace.h"
#include "monocypher.h"

#include <stdint.h>
#include <string.h>

#define DATA_BIND_CONTRACT_FINGERPRINT_DOMAIN "SaltsUtils.DataBind.Contract.v2"

static void fingerprint_u8(crypto_blake2b_ctx *ctx, uint8_t value) {
  crypto_blake2b_update(ctx, &value, sizeof(value));
}

static void fingerprint_u64(crypto_blake2b_ctx *ctx, uint64_t value) {
  uint8_t encoded[8];
  size_t i;
  for (i = 0u; i < sizeof(encoded); ++i)
    encoded[i] = (uint8_t)(value >> (i * 8U));
  crypto_blake2b_update(ctx, encoded, sizeof(encoded));
}

static void fingerprint_text(crypto_blake2b_ctx *ctx, const char *text) {
  size_t len;
  if (text == NULL) {
    fingerprint_u64(ctx, UINT64_MAX);
    return;
  }
  len = strlen(text);
  fingerprint_u64(ctx, (uint64_t)len);
  if (len != 0u)
    crypto_blake2b_update(ctx, (const uint8_t *)text, len);
}

static int fingerprint_annotations(
    crypto_blake2b_ctx *ctx, const IdlAnnotation *annotations, size_t count) {
  size_t i, j;
  if (count != 0u && annotations == NULL) return 0;
  fingerprint_u64(ctx, (uint64_t)count);
  for (i = 0u; i < count; ++i) {
    const IdlAnnotation *ann = &annotations[i];
    if (ann->argument_count != 0u && ann->arguments == NULL) return 0;
    fingerprint_text(ctx, ann->name);
    fingerprint_text(ctx, ann->value);
    fingerprint_u8(ctx, ann->bare ? 1u : 0u);
    fingerprint_u64(ctx, (uint64_t)ann->argument_count);
    for (j = 0u; j < ann->argument_count; ++j)
      fingerprint_text(ctx, ann->arguments[j]);
  }
  return 1;
}

static int fingerprint_constraints(
    crypto_blake2b_ctx *ctx, const IdlConstraint *constraints, size_t count) {
  size_t i;
  if (count != 0u && constraints == NULL) return 0;
  fingerprint_u64(ctx, (uint64_t)count);
  for (i = 0u; i < count; ++i) {
    const IdlConstraint *c = &constraints[i];
    fingerprint_text(ctx, c->kind);
    fingerprint_text(ctx, c->value);
    fingerprint_text(ctx, c->minimum);
    fingerprint_text(ctx, c->maximum);
    fingerprint_text(ctx, c->pattern);
  }
  return 1;
}

static int fingerprint_fields(
    crypto_blake2b_ctx *ctx, const IdlField *fields, size_t count) {
  size_t i;
  if (count != 0u && fields == NULL) return 0;
  fingerprint_u64(ctx, (uint64_t)count);
  for (i = 0u; i < count; ++i) {
    const IdlField *field = &fields[i];
    fingerprint_text(ctx, field->name);
    fingerprint_text(ctx, field->type_name);
    fingerprint_u64(ctx, (uint64_t)field->collection_kind);
    fingerprint_text(ctx, field->inner_type);
    fingerprint_text(ctx, field->key_type);
    fingerprint_text(ctx, field->value_type);
    fingerprint_text(ctx, field->length);
    fingerprint_text(ctx, field->default_value);
    fingerprint_u8(ctx, field->optional ? 1u : 0u);
    fingerprint_u8(ctx, field->nullable ? 1u : 0u);
    if (!fingerprint_constraints(ctx, field->constraints, field->constraint_count) ||
        !fingerprint_annotations(ctx, field->annotations, field->annotation_count))
      return 0;
  }
  return 1;
}

int data_bind_contract_fingerprint(
    const IdlContract *contract,
    uint8_t out[DATA_BIND_CONTRACT_FINGERPRINT_SIZE]) {
  crypto_blake2b_ctx ctx;
  static const uint8_t domain[] = DATA_BIND_CONTRACT_FINGERPRINT_DOMAIN;
  size_t i, j, k;
  if (contract == NULL || out == NULL ||
      contract->size < sizeof(IdlContract) ||
      contract->abi_version != IDL_CONTRACT_ABI_VERSION)
    return 0;
  if ((contract->data_count != 0u && contract->data == NULL) ||
      (contract->service_count != 0u && contract->services == NULL) ||
      (contract->channel_count != 0u && contract->channels == NULL) ||
      (contract->component_count != 0u && contract->components == NULL))
    return 0;

  crypto_blake2b_init(&ctx, DATA_BIND_CONTRACT_FINGERPRINT_SIZE);
  crypto_blake2b_update(&ctx, domain, sizeof(domain) - 1u);

  fingerprint_text(&ctx, contract->name);
  fingerprint_text(&ctx, contract->version);
  if (!fingerprint_annotations(&ctx, contract->annotations, contract->annotation_count))
    return 0;

  fingerprint_u64(&ctx, (uint64_t)contract->data_count);
  for (i = 0u; i < contract->data_count; ++i) {
    const IdlDataDecl *decl = &contract->data[i];
    if (decl->enum_item_count != 0u && decl->enum_items == NULL) return 0;
    fingerprint_u64(&ctx, (uint64_t)decl->kind);
    fingerprint_text(&ctx, decl->name);
    fingerprint_text(&ctx, decl->underlying_type);
    fingerprint_u8(&ctx, decl->flags ? 1u : 0u);
    if (!fingerprint_fields(&ctx, decl->fields, decl->field_count)) return 0;
    fingerprint_u64(&ctx, (uint64_t)decl->enum_item_count);
    for (j = 0u; j < decl->enum_item_count; ++j) {
      fingerprint_text(&ctx, decl->enum_items[j].name);
      fingerprint_text(&ctx, decl->enum_items[j].value);
    }
    if (!fingerprint_annotations(&ctx, decl->annotations, decl->annotation_count))
      return 0;
  }

  fingerprint_u64(&ctx, (uint64_t)contract->service_count);
  for (i = 0u; i < contract->service_count; ++i) {
    const IdlService *service = &contract->services[i];
    if (service->operation_count != 0u && service->operations == NULL) return 0;
    fingerprint_text(&ctx, service->name);
    fingerprint_u64(&ctx, (uint64_t)service->operation_count);
    for (j = 0u; j < service->operation_count; ++j) {
      const IdlOperation *op = &service->operations[j];
      if (op->error_count != 0u && op->error_types == NULL) return 0;
      fingerprint_text(&ctx, op->name);
      fingerprint_text(&ctx, op->request_type);
      fingerprint_text(&ctx, op->response_type);
      fingerprint_u64(&ctx, (uint64_t)op->error_count);
      for (k = 0u; k < op->error_count; ++k)
        fingerprint_text(&ctx, op->error_types[k]);
      if (!fingerprint_annotations(&ctx, op->annotations, op->annotation_count))
        return 0;
    }
    if (!fingerprint_annotations(&ctx, service->annotations, service->annotation_count))
      return 0;
  }

  fingerprint_u64(&ctx, (uint64_t)contract->channel_count);
  for (i = 0u; i < contract->channel_count; ++i) {
    const IdlChannel *ch = &contract->channels[i];
    fingerprint_text(&ctx, ch->name);
    fingerprint_text(&ctx, ch->qualified_name);
    fingerprint_text(&ctx, ch->message_type);
    if (!fingerprint_annotations(&ctx, ch->annotations, ch->annotation_count))
      return 0;
  }

  fingerprint_u64(&ctx, (uint64_t)contract->component_count);
  for (i = 0u; i < contract->component_count; ++i) {
    const IdlComponent *comp = &contract->components[i];
    if (comp->capability_count != 0u && comp->capabilities == NULL) return 0;
    fingerprint_text(&ctx, comp->name);
    fingerprint_text(&ctx, comp->qualified_name);
    fingerprint_u64(&ctx, (uint64_t)comp->capability_count);
    for (j = 0u; j < comp->capability_count; ++j) {
      fingerprint_u64(&ctx, (uint64_t)comp->capabilities[j].kind);
      fingerprint_text(&ctx, comp->capabilities[j].name);
      fingerprint_text(&ctx, comp->capabilities[j].qualified_name);
    }
    if (!fingerprint_annotations(&ctx, comp->annotations, comp->annotation_count))
      return 0;
  }

  crypto_blake2b_final(&ctx, out);
  return 1;
}
