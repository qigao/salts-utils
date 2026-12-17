#include "owned_error.plugin_client.h"

#include <type_traits>

static_assert(std::is_standard_layout_v<
    databind_16_OwnedErrorPlugin_5_Store_4_Read__error>);

int main() {
  databind_16_OwnedErrorPlugin_5_Store_4_Read__error error = {};
  if (databind_16_OwnedErrorPlugin_5_Store_4_Read__error_init(&error) !=
      CMETA_OK)
    return 1;
  if (databind_16_OwnedErrorPlugin_5_Store_4_Read__error_select(
          &error,
          databind_16_OwnedErrorPlugin_5_Store_4_Read__error_error_1) !=
      CMETA_OK)
    return 2;
  databind_16_OwnedErrorPlugin_5_Store_4_Read__error_destroy(&error);
  return error.tag ==
                 databind_16_OwnedErrorPlugin_5_Store_4_Read__error_None
             ? 0
             : 3;
}
