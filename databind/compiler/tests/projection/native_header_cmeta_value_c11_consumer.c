#include "native_value_fixture.h"
#include "data_bind_native.h"

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

int main(void) {
  ValuePacket_native_cmeta_binding view = {0};
  ValuePacket_native_cmeta_binding owner = {0};
  ValuePacket source = {0}, copy = {0}, moved = {0};
  bool is_zero = false;
  ValuePacket_native_cmeta_binding bound_storage = {0};
  DataBindNativeTypeBinding native_binding = {0};
  DataBindNativeOptions options = DATA_BIND_NATIVE_OPTIONS_INIT;
  DataBindNativeDiagnostic diagnostic = DATA_BIND_NATIVE_DIAGNOSTIC_INIT;
  DataBindNativePlan *plan = NULL;
  ValuePacket executable = {0};
  unsigned char workspace[16384] = {0};

  if (ValuePacket_native_type_binding(NULL, &native_binding) == 0 ||
      ValuePacket_native_type_binding(&bound_storage, &native_binding) != 0 ||
      native_binding.data != &bound_storage.data ||
      strcmp(native_binding.idl_type_name, "ValuePacket") != 0 ||
      native_binding.presence_count != 0u ||
      native_binding.null_count != 0u)
    return 11;
  if (ValuePacket_native_cmeta_bind(&view) != 0 ||
      view.reflection.mode != CMETA_DATA_REFLECTION_VIEW ||
      cmeta_data_value_traits_supported(&view.data))
    return 1;
  if (ValuePacket_native_cmeta_value_bind(NULL) == 0 ||
      ValuePacket_native_cmeta_value_bind(&owner) != 0 ||
      owner.reflection.mode != CMETA_DATA_REFLECTION_VALUE ||
      !cmeta_data_desc_valid(&owner.data) ||
      !cmeta_data_value_traits_supported(&owner.data) ||
      !cmeta_data_struct_constructible(&owner.data))
    return 2;

  if (cmeta_data_value_init_zero(&owner.data, &source) != CMETA_OK ||
      cmeta_data_value_init_zero(&owner.data, &copy) != CMETA_OK ||
      cmeta_data_value_init_zero(&owner.data, &moved) != CMETA_OK)
    return 3;
  source.count = 91u;
  source.delta = -17;
  source.active = true;
  if (cmeta_data_value_copy(&owner.data, &copy, &source) != CMETA_OK ||
      copy.count != 91u || copy.delta != -17 || !copy.active)
    return 4;
  if (cmeta_data_value_move(&owner.data, &moved, &copy) != CMETA_OK ||
      moved.count != 91u || moved.delta != -17 || !moved.active ||
      cmeta_data_value_is_zero(&owner.data, &copy, &is_zero) != CMETA_OK ||
      !is_zero)
    return 5;
  if (cmeta_data_value_restore_zero(&owner.data, &moved) != CMETA_OK ||
      cmeta_data_value_is_zero(&owner.data, &moved, &is_zero) != CMETA_OK ||
      !is_zero ||
      cmeta_data_value_restore_zero(&owner.data, &source) != CMETA_OK)
    return 6;

  /* No caller-invisible snapshot may survive across binding relocations:
   * providers and shape pointers belong to the final owner object. */
  if (owner.data.shape != &owner.reflection ||
      owner.reflection.structure.layout != &owner.layout ||
      owner.reflection.structure.fields != owner.data_fields ||
      owner.layout.fields != owner.layout_fields ||
      strcmp(owner.data.stable_id, "tbe.native.NativeValue.v1.ValuePacket.data") != 0)
    return 7;
  /* Prove the generated VALUE descriptor admits the real native DataBind
   * execution plan, not only CMeta's standalone copy/move facade. Neither
   * BinaryFormatPlan nor the old generated *_native.c participates here. */
  options.workspace = workspace;
  options.workspace_bytes = sizeof(workspace);
  options.max_depth = 16u;
  options.max_items = 128u;
  options.max_owned_bytes = sizeof(workspace);
  if (data_bind_native_plan_compile(
          &options, &owner.data, &plan, &diagnostic) != DATA_BIND_OK ||
      plan == NULL ||
      data_bind_native_plan_data(plan) != &owner.data) {
    data_bind_native_plan_free(plan);
    return 8;
  }
  if (data_bind_native_plan_init(
          plan, &options, &executable, sizeof(executable),
          &diagnostic) != DATA_BIND_OK) {
    data_bind_native_plan_free(plan);
    return 9;
  }
  executable.count = 37u;
  executable.delta = -5;
  executable.active = true;
  if (data_bind_native_plan_clear(
          plan, &options, &executable, sizeof(executable),
          &diagnostic) != DATA_BIND_OK ||
      executable.count != 0u || executable.delta != 0 ||
      executable.active) {
    data_bind_native_plan_free(plan);
    return 10;
  }
  data_bind_native_plan_free(plan);

  /* Exercise NativeSourceIR CMeta primitives: fixed bytes, fixed array,
   * 64-bit cmeta_flags, and owned cmeta_variant inside one VALUE record. */
  {
    PrimitiveValue_native_cmeta_binding prim_owner = {0};
    PrimitiveValue src = {0}, dst = {0}, moved_prim = {0};
    Perms combined = {0};
    const uint32_t *code_ptr = NULL;
    const databind_native_text *text_ptr = NULL;
    databind_native_text greeting = {0};
    bool prim_zero = false;

    if (!cmeta_data_desc_valid(Perms_cmeta_data()) ||
        !cmeta_data_desc_valid(Choice_cmeta_data()) ||
        Choice_validate() != CMETA_OK ||
        PrimitiveValue_native_cmeta_value_bind(&prim_owner) != 0 ||
        !cmeta_data_desc_valid(&prim_owner.data) ||
        !cmeta_data_value_traits_supported(&prim_owner.data) ||
        !cmeta_data_struct_constructible(&prim_owner.data))
      return 12;

    if (Perms_or(Perms_Read, Perms_Admin, &combined) != CMETA_OK ||
        !Perms_contains(combined, Perms_Read) ||
        !Perms_contains(combined, Perms_Admin) ||
        Perms_contains(combined, Perms_Write))
      return 13;

    if (cmeta_data_value_init_zero(&prim_owner.data, &src) != CMETA_OK ||
        cmeta_data_value_init_zero(&prim_owner.data, &dst) != CMETA_OK ||
        cmeta_data_value_init_zero(&prim_owner.data, &moved_prim) != CMETA_OK)
      return 14;

    src.digest[0] = 0xABu;
    src.digest[15] = 0xCDu;
    src.lanes[0] = 11u;
    src.lanes[3] = 44u;
    src.perms = combined;
    {
      const uint32_t code = 77u;
      if (Choice_copy_code(&src.choice, &code) != CMETA_OK ||
          (code_ptr = Choice_get_code(&src.choice)) == NULL ||
          *code_ptr != 77u)
        return 15;
    }
    Choice_destroy(&src.choice);
    greeting.data = (char *)malloc(6u);
    if (greeting.data == NULL) return 16;
    memcpy(greeting.data, "hello", 6u);
    greeting.size = 5u;
    if (Choice_copy_text(&src.choice, &greeting) != CMETA_OK) {
      free(greeting.data);
      return 17;
    }
    free(greeting.data);

    if (cmeta_data_value_copy(&prim_owner.data, &dst, &src) != CMETA_OK ||
        dst.digest[0] != 0xABu || dst.digest[15] != 0xCDu ||
        dst.lanes[0] != 11u || dst.lanes[3] != 44u ||
        !Perms_contains(dst.perms, Perms_Admin) ||
        (text_ptr = Choice_get_text(&dst.choice)) == NULL ||
        text_ptr->size != 5u || memcmp(text_ptr->data, "hello", 5u) != 0)
      return 18;

    if (cmeta_data_value_move(&prim_owner.data, &moved_prim, &dst) != CMETA_OK ||
        cmeta_data_value_is_zero(&prim_owner.data, &dst, &prim_zero) != CMETA_OK ||
        !prim_zero ||
        (text_ptr = Choice_get_text(&moved_prim.choice)) == NULL ||
        text_ptr->size != 5u || memcmp(text_ptr->data, "hello", 5u) != 0)
      return 19;

    if (cmeta_data_value_restore_zero(&prim_owner.data, &moved_prim) != CMETA_OK ||
        cmeta_data_value_is_zero(&prim_owner.data, &moved_prim, &prim_zero) != CMETA_OK ||
        !prim_zero ||
        cmeta_data_value_restore_zero(&prim_owner.data, &src) != CMETA_OK)
      return 20;

    PrimitiveValue_init(&src);
    PrimitiveValue_init(&dst);
    src.perms = combined;
    src.lanes[2] = 99u;
    if (PrimitiveValue_clone(&dst, &src) != 0 ||
        dst.lanes[2] != 99u || !Perms_contains(dst.perms, Perms_Read))
      return 21;
    PrimitiveValue_clear(&dst);
    PrimitiveValue_clear(&src);
  }
  return 0;
}
