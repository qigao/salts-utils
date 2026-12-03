include_guard(DIRECTORY)

# Read the installed paths from Slate's SDK manifest. The CMake interface
# names and link requirements retain the existing find_package contract.
function(_saltsutils_import name kind artifact)
  add_library(Salts::${name} ${kind} IMPORTED)
  set_target_properties(Salts::${name} PROPERTIES
    INTERFACE_INCLUDE_DIRECTORIES "${PACKAGE_PREFIX_DIR}/include")
  if(kind STREQUAL "INTERFACE")
    return()
  endif()

  set(_package_dir "${PACKAGE_PREFIX_DIR}/share/slate/${artifact}")
  file(READ "${_package_dir}/pkg.json" _package)
  string(JSON _link GET "${_package}" public libs 0)
  string(JSON _os GET "${_package}" os)
  if(kind STREQUAL "SHARED" AND _os STREQUAL "windows")
    string(JSON _runtime GET "${_package}" runtimeBins 0)
    set_target_properties(Salts::${name} PROPERTIES
      IMPORTED_LOCATION "${_package_dir}/${_runtime}"
      IMPORTED_IMPLIB "${_package_dir}/${_link}")
  else()
    set_target_properties(Salts::${name} PROPERTIES
      IMPORTED_LOCATION "${_package_dir}/${_link}")
  endif()
endfunction()

_saltsutils_import(Mustache STATIC mustache)
_saltsutils_import(JinjaCMeta SHARED jinja)
_saltsutils_import(Schema STATIC databind_schema)
_saltsutils_import(IDL STATIC databind_idl)
_saltsutils_import(DataBindProducer STATIC data_bind_producer)
_saltsutils_import(DataBind SHARED data_bind)
_saltsutils_import(DataBindPlugin INTERFACE data_bind_plugin)
_saltsutils_import(Bindings STATIC salts_bindings)
_saltsutils_import(BindingsCpp INTERFACE salts_bindings_cpp)
_saltsutils_import(Lua STATIC salts_lua_binding)
_saltsutils_import(QuickJS STATIC salts_quickjs_binding)

set_property(TARGET Salts::Mustache APPEND PROPERTY
  INTERFACE_INCLUDE_DIRECTORIES "${PACKAGE_PREFIX_DIR}/include/mustache")
set_property(TARGET Salts::JinjaCMeta APPEND PROPERTY
  INTERFACE_INCLUDE_DIRECTORIES "${PACKAGE_PREFIX_DIR}/include/jinja")

set_target_properties(Salts::Mustache PROPERTIES INTERFACE_LINK_LIBRARIES
  "$<LINK_ONLY:Salts::JsonParser>;$<LINK_ONLY:Salts::XmlParser>;Salts::Core")
set_target_properties(Salts::JinjaCMeta PROPERTIES INTERFACE_LINK_LIBRARIES
  "CMeta::CMeta;Salts::Core")
set_target_properties(Salts::Schema PROPERTIES
  INTERFACE_LINK_LIBRARIES "CMeta::CMeta;$<LINK_ONLY:Salts::Core>"
  INTERFACE_COMPILE_FEATURES c_std_11)
set_target_properties(Salts::IDL PROPERTIES
  INTERFACE_LINK_LIBRARIES "$<LINK_ONLY:Salts::Schema>;$<LINK_ONLY:Salts::Core>"
  INTERFACE_COMPILE_FEATURES c_std_11)
set_target_properties(Salts::DataBindProducer PROPERTIES
  INTERFACE_LINK_LIBRARIES Salts::Bindings INTERFACE_COMPILE_FEATURES c_std_11)
set_target_properties(Salts::DataBind PROPERTIES INTERFACE_LINK_LIBRARIES
  "Salts::Core;CMeta::CMeta;CMeta::CSTL;Salts::CSerde;CMeta::CFlow")
set_target_properties(Salts::DataBindPlugin PROPERTIES INTERFACE_LINK_LIBRARIES
  "Salts::DataBind;CMeta::Plugin")
set_target_properties(Salts::Bindings PROPERTIES INTERFACE_LINK_LIBRARIES CMeta::CMeta)
set_target_properties(Salts::BindingsCpp PROPERTIES
  INTERFACE_LINK_LIBRARIES Salts::Bindings INTERFACE_COMPILE_FEATURES cxx_std_17)
set_target_properties(Salts::Lua PROPERTIES
  INTERFACE_LINK_LIBRARIES "Salts::Bindings;lua" INTERFACE_COMPILE_FEATURES c_std_11)
set_target_properties(Salts::QuickJS PROPERTIES
  INTERFACE_LINK_LIBRARIES "Salts::Bindings;qjs" INTERFACE_COMPILE_FEATURES c_std_11)
