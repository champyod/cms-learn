find_package(PkgConfig QUIET)

find_package(unofficial-sodium CONFIG QUIET)
if(TARGET unofficial-sodium::sodium)
  set(CMS_CONTROL_SODIUM_TARGET unofficial-sodium::sodium)
elseif(PkgConfig_FOUND)
  pkg_check_modules(CONTROL_SODIUM REQUIRED IMPORTED_TARGET libsodium)
  set(CMS_CONTROL_SODIUM_TARGET PkgConfig::CONTROL_SODIUM)
else()
  message(FATAL_ERROR "libsodium not found via unofficial-sodium CONFIG or PkgConfig")
endif()

add_library(cms_control_lib STATIC
  src/audit_ledger.cpp
  src/config_store.cpp
  src/idempotency.cpp
  src/json_util.cpp
  src/secret_store.cpp
  src/uds_server.cpp)
add_library(cms::control_lib ALIAS cms_control_lib)

target_include_directories(cms_control_lib PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:include>")

target_link_libraries(cms_control_lib
  PUBLIC cms::wave1_core cms::wave1_db
  PRIVATE ${CMS_CONTROL_SODIUM_TARGET})

target_compile_features(cms_control_lib PUBLIC cxx_std_26)
cms_apply_warnings(cms_control_lib PRIVATE)
cms_apply_hardening(cms_control_lib)
cms_apply_sanitizers(cms_control_lib)

if(TARGET cms::rpc)
  add_library(cms_control_service_lib STATIC
    src/admin_mtls_service.cpp
    src/event_mesh.cpp
    src/grpc_service.cpp
    src/key_material.cpp
    src/otlp_runtime.cpp
    src/outbox_relay.cpp
    src/service_config.cpp
    src/time_util.cpp)
  target_include_directories(cms_control_service_lib PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/src>")
  target_link_libraries(cms_control_service_lib
    PUBLIC cms::control_lib cms::rpc cms::proto cms::wave1_db)
  target_compile_features(cms_control_service_lib PUBLIC cxx_std_26)
  cms_apply_warnings(cms_control_service_lib PRIVATE)
  cms_apply_hardening(cms_control_service_lib)
  cms_apply_sanitizers(cms_control_service_lib)

  add_executable(cms_control_service src/service_main.cpp)
  set_target_properties(cms_control_service PROPERTIES OUTPUT_NAME cms_control)
  target_link_libraries(cms_control_service PRIVATE cms_control_service_lib)
  target_compile_features(cms_control_service PRIVATE cxx_std_26)
  cms_apply_warnings(cms_control_service PRIVATE)
  cms_apply_hardening(cms_control_service)
  cms_apply_sanitizers(cms_control_service)
else()
  message(STATUS "control: cms::rpc/cms::proto unavailable; cms_control_service executable is skipped")
endif()

if(CMS_BUILD_TESTS)
  add_executable(cms_control_tests tests/control_test.cpp)
  target_link_libraries(cms_control_tests PRIVATE cms::control_lib)
  target_compile_features(cms_control_tests PRIVATE cxx_std_26)
  cms_apply_warnings(cms_control_tests PRIVATE)
  cms_apply_hardening(cms_control_tests)
  cms_apply_sanitizers(cms_control_tests)
  add_test(NAME cms_control_tests COMMAND cms_control_tests)
  if(DEFINED CMS_LEARN_TEST_ENVIRONMENT)
    set_tests_properties(cms_control_tests PROPERTIES ENVIRONMENT "${CMS_LEARN_TEST_ENVIRONMENT}")
  endif()

  if(TARGET cms::rpc)
    add_executable(cms_control_service_tests tests/service_test.cpp)
    target_link_libraries(cms_control_service_tests PRIVATE cms_control_service_lib)
    target_compile_features(cms_control_service_tests PRIVATE cxx_std_26)
    cms_apply_warnings(cms_control_service_tests PRIVATE)
    cms_apply_hardening(cms_control_service_tests)
    cms_apply_sanitizers(cms_control_service_tests)
    add_test(NAME cms_control_service_tests COMMAND cms_control_service_tests)
    if(DEFINED CMS_LEARN_TEST_ENVIRONMENT)
      set_tests_properties(cms_control_service_tests
        PROPERTIES ENVIRONMENT "${CMS_LEARN_TEST_ENVIRONMENT}")
    endif()
  endif()
endif()
