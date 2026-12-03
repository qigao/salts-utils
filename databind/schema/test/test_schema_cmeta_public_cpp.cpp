#include "schema_cmeta.h"

/* Verify standalone schema_cmeta.h declarations before including idl_contract.h. */
static const cmeta_data_desc *standalone_probe(void) {
    return schema_cmeta_builtin_data("int32");
}

#include "idl_contract.h"

#include <cstring>

int main() {
    if (standalone_probe() != &cmeta_data_int32) return 4;
    const IdlContract contract = {
        sizeof(IdlContract), IDL_CONTRACT_ABI_VERSION,
        "Typed", "1", 0u, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr, 0u, nullptr};
    const IdlField field = {
        "value", "int32", IDL_COLLECTION_NONE,
        nullptr, nullptr, nullptr, nullptr, nullptr,
        0, 0, 0u, nullptr, 0u, nullptr};
    schema_cmeta_field_type resolved = {};

    if (!schema_cmeta_field_resolve(&contract, &field, &resolved)) return 1;
    if (resolved.kind != CMETA_DATA_SINT || resolved.data == nullptr) return 2;
    if (std::strcmp(resolved.data->stable_id, cmeta_data_int32.stable_id) != 0) return 3;
    return 0;
}
