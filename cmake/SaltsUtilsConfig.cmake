get_filename_component(PACKAGE_PREFIX_DIR "${CMAKE_CURRENT_LIST_DIR}/../../.." ABSOLUTE)
include("${CMAKE_CURRENT_LIST_DIR}/SaltsUtilsTargets.cmake")
set(SaltsUtils_IDLC_HINT "${PACKAGE_PREFIX_DIR}/bin")
include("${CMAKE_CURRENT_LIST_DIR}/IDL.cmake")
