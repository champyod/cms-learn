find_package(PkgConfig QUIET)

find_package(unofficial-sodium CONFIG QUIET)
if(TARGET unofficial-sodium::sodium)
  set(CMS_BANK_SODIUM_TARGET unofficial-sodium::sodium)
elseif(PkgConfig_FOUND)
  pkg_check_modules(BANK_SODIUM REQUIRED IMPORTED_TARGET libsodium)
  set(CMS_BANK_SODIUM_TARGET PkgConfig::BANK_SODIUM)
else()
  message(FATAL_ERROR "libsodium not found via unofficial-sodium CONFIG or PkgConfig")
endif()

add_library(cms_bank_lib STATIC
  src/cache.cpp
  src/event_mesh.cpp
  src/glicko2.cpp
  src/mathml_sanitizer.cpp
  src/task_idempotency.cpp
  src/task_manifest.cpp
  src/task_bank.cpp)
add_library(cms::bank_lib ALIAS cms_bank_lib)

target_include_directories(cms_bank_lib PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:include>")

target_link_libraries(cms_bank_lib
  PUBLIC cms::wave1_core cms::wave1_db
  PRIVATE ${CMS_BANK_SODIUM_TARGET})

target_compile_features(cms_bank_lib PUBLIC cxx_std_26)
cms_apply_warnings(cms_bank_lib PRIVATE)
cms_apply_hardening(cms_bank_lib)
cms_apply_sanitizers(cms_bank_lib)

if(TARGET cms::rpc AND TARGET cms::proto)
  add_executable(cms_bank_service
    src/bank_service_read.cpp
    src/bank_service_write.cpp
    src/grpc_util.cpp
    src/mapping.cpp
    src/service_main.cpp)
  set_target_properties(cms_bank_service PROPERTIES OUTPUT_NAME cms_bank)
  target_link_libraries(cms_bank_service PRIVATE cms::bank_lib cms::rpc cms::proto)
  target_compile_features(cms_bank_service PRIVATE cxx_std_26)
  cms_apply_warnings(cms_bank_service PRIVATE)
  cms_apply_hardening(cms_bank_service)
  cms_apply_sanitizers(cms_bank_service)
endif()

if(CMS_BUILD_TESTS)
  add_executable(cms_bank_tests tests/bank_test.cpp)
  target_link_libraries(cms_bank_tests PRIVATE cms::bank_lib)
  target_compile_features(cms_bank_tests PRIVATE cxx_std_26)
  cms_apply_warnings(cms_bank_tests PRIVATE)
  cms_apply_hardening(cms_bank_tests)
  cms_apply_sanitizers(cms_bank_tests)
  add_test(NAME cms_bank_tests COMMAND cms_bank_tests)
  if(DEFINED CMS_LEARN_TEST_ENVIRONMENT)
    set_tests_properties(cms_bank_tests PROPERTIES ENVIRONMENT "${CMS_LEARN_TEST_ENVIRONMENT}")
  endif()
  if(TARGET cms::rpc AND TARGET cms::proto)
    add_executable(cms_bank_rpc_test
      tests/bank_rpc_test.cpp
      src/bank_service_read.cpp
      src/bank_service_write.cpp
      src/grpc_util.cpp
      src/mapping.cpp)
    target_link_libraries(cms_bank_rpc_test PRIVATE cms::bank_lib cms::rpc cms::proto)
    target_compile_features(cms_bank_rpc_test PRIVATE cxx_std_26)
    cms_apply_warnings(cms_bank_rpc_test PRIVATE)
    cms_apply_hardening(cms_bank_rpc_test)
    cms_apply_sanitizers(cms_bank_rpc_test)
    add_test(NAME cms_bank_rpc_test COMMAND cms_bank_rpc_test)
    if(DEFINED CMS_LEARN_TEST_ENVIRONMENT)
      set_tests_properties(cms_bank_rpc_test PROPERTIES ENVIRONMENT "${CMS_LEARN_TEST_ENVIRONMENT}")
    endif()
  endif()
endif()

# Legacy bank library and tools kept for the retired monolith gates (ADR 0092).
find_package(simdjson CONFIG REQUIRED)
find_package(Drogon CONFIG REQUIRED)
include(DrogonCompat)
cms_learn_align_jsoncpp()

add_library(cms_bank STATIC
  legacy/src/bank.cpp
  legacy/src/curriculum.cpp
  legacy/src/task_files.cpp
  legacy/src/task_manifest.cpp
  legacy/src/track_stage.cpp
  legacy/src/tracks.cpp
  legacy/src/seed.cpp
  legacy/src/seed_curriculum.cpp
  legacy/src/next_task.cpp
  legacy/src/visibility.cpp
  legacy/src/scoring.cpp)
add_library(cms::bank ALIAS cms_bank)

target_include_directories(cms_bank PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/legacy/include>"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/legacy/src")

target_link_libraries(cms_bank PUBLIC cms::core cms::db cms::db_drogon
                                     simdjson::simdjson ${CMS_BANK_SODIUM_TARGET})
cms_apply_warnings(cms_bank PUBLIC)
cms_apply_hardening(cms_bank)
cms_apply_sanitizers(cms_bank)

add_executable(cms_seed_content legacy/src/main.cpp)
target_link_libraries(cms_seed_content PRIVATE cms::bank cms::object_store)
cms_apply_warnings(cms_seed_content PRIVATE)
cms_apply_hardening(cms_seed_content)
cms_apply_sanitizers(cms_seed_content)

# The one printable view of the encoded audience values, so a shell gate can build them without
# re-deriving 2^48.
add_executable(cms_principal_value legacy/src/principal_value_main.cpp)
target_link_libraries(cms_principal_value PRIVATE cms::bank)
cms_apply_warnings(cms_principal_value PRIVATE)
cms_apply_hardening(cms_principal_value)
cms_apply_sanitizers(cms_principal_value)

if(CMS_BUILD_TESTS)
  find_package(Catch2 3 CONFIG QUIET)
  if(Catch2_FOUND)
    add_executable(cms_legacy_bank_tests legacy/tests/bank_test.cpp)
    target_link_libraries(cms_legacy_bank_tests PRIVATE cms::bank Catch2::Catch2WithMain)
    target_compile_definitions(cms_legacy_bank_tests PRIVATE
      CMS_CONTENT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../content")
    cms_apply_warnings(cms_legacy_bank_tests PRIVATE)
    cms_apply_hardening(cms_legacy_bank_tests)
    cms_apply_sanitizers(cms_legacy_bank_tests)

    add_executable(cms_curriculum_tests legacy/tests/curriculum_test.cpp)
    target_link_libraries(cms_curriculum_tests PRIVATE cms::bank Catch2::Catch2WithMain)
    target_compile_definitions(cms_curriculum_tests PRIVATE
      CMS_CONTENT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../content")
    cms_apply_warnings(cms_curriculum_tests PRIVATE)
    cms_apply_hardening(cms_curriculum_tests)
    cms_apply_sanitizers(cms_curriculum_tests)
    catch_discover_tests(cms_curriculum_tests)

    add_executable(cms_serve_tests legacy/tests/serve_test.cpp)
    target_link_libraries(cms_serve_tests PRIVATE cms::bank Catch2::Catch2WithMain)
    target_compile_definitions(cms_serve_tests PRIVATE
      CMS_CONTENT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../content")
    cms_apply_warnings(cms_serve_tests PRIVATE)
    cms_apply_hardening(cms_serve_tests)
    cms_apply_sanitizers(cms_serve_tests)
    catch_discover_tests(cms_serve_tests)

    add_executable(cms_fields_tests legacy/tests/fields_test.cpp)
    target_link_libraries(cms_fields_tests PRIVATE cms::bank Catch2::Catch2WithMain)
    cms_apply_warnings(cms_fields_tests PRIVATE)
    cms_apply_hardening(cms_fields_tests)
    cms_apply_sanitizers(cms_fields_tests)
    catch_discover_tests(cms_fields_tests)

    add_executable(cms_seed_objects_tests legacy/tests/seed_objects_test.cpp)
    target_link_libraries(cms_seed_objects_tests PRIVATE cms::bank cms::object_store Catch2::Catch2WithMain)
    target_compile_definitions(cms_seed_objects_tests PRIVATE
      CMS_CONTENT_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../../content")
    cms_apply_warnings(cms_seed_objects_tests PRIVATE)
    cms_apply_hardening(cms_seed_objects_tests)
    cms_apply_sanitizers(cms_seed_objects_tests)
    catch_discover_tests(cms_seed_objects_tests)

    add_executable(cms_subtasks_tests legacy/tests/subtasks_test.cpp)
    target_link_libraries(cms_subtasks_tests PRIVATE cms::bank Catch2::Catch2WithMain)
    cms_apply_warnings(cms_subtasks_tests PRIVATE)
    cms_apply_hardening(cms_subtasks_tests)
    cms_apply_sanitizers(cms_subtasks_tests)
    catch_discover_tests(cms_subtasks_tests)

    add_executable(cms_visibility_tests legacy/tests/visibility_test.cpp)
    target_link_libraries(cms_visibility_tests PRIVATE cms::bank Catch2::Catch2WithMain)
    cms_apply_warnings(cms_visibility_tests PRIVATE)
    cms_apply_hardening(cms_visibility_tests)
    cms_apply_sanitizers(cms_visibility_tests)
    catch_discover_tests(cms_visibility_tests)

    include(Catch)
    catch_discover_tests(cms_legacy_bank_tests)
  endif()
endif()
