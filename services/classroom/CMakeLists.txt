find_package(PkgConfig QUIET)

find_package(unofficial-sodium CONFIG QUIET)
if(TARGET unofficial-sodium::sodium)
  set(CMS_CLASSROOM_SODIUM_TARGET unofficial-sodium::sodium)
elseif(PkgConfig_FOUND)
  pkg_check_modules(CLASSROOM_SODIUM REQUIRED IMPORTED_TARGET libsodium)
  set(CMS_CLASSROOM_SODIUM_TARGET PkgConfig::CLASSROOM_SODIUM)
else()
  message(FATAL_ERROR "libsodium not found via unofficial-sodium CONFIG or PkgConfig")
endif()

set(CLASSROOM_TREE_SITTER_MIN_VERSION "0.26.9")
set(CLASSROOM_TREE_SITTER_C_MIN_VERSION "0.24.1")
if(PkgConfig_FOUND)
  pkg_check_modules(CLASSROOM_TREE_SITTER QUIET IMPORTED_TARGET "tree-sitter>=${CLASSROOM_TREE_SITTER_MIN_VERSION}")
  pkg_check_modules(CLASSROOM_TREE_SITTER_C QUIET IMPORTED_TARGET "tree-sitter-c>=${CLASSROOM_TREE_SITTER_C_MIN_VERSION}")
endif()

if(TARGET PkgConfig::CLASSROOM_TREE_SITTER)
  set(CMS_CLASSROOM_TREE_SITTER_TARGET PkgConfig::CLASSROOM_TREE_SITTER)
else()
  find_library(CLASSROOM_TREE_SITTER_LIB NAMES tree-sitter REQUIRED)
  find_path(CLASSROOM_TREE_SITTER_INCLUDE_DIR NAMES tree_sitter/api.h REQUIRED)
  add_library(cms_classroom_tree_sitter UNKNOWN IMPORTED)
  set_target_properties(cms_classroom_tree_sitter PROPERTIES
    IMPORTED_LOCATION "${CLASSROOM_TREE_SITTER_LIB}"
    INTERFACE_INCLUDE_DIRECTORIES "${CLASSROOM_TREE_SITTER_INCLUDE_DIR}")
  set(CMS_CLASSROOM_TREE_SITTER_TARGET cms_classroom_tree_sitter)
endif()

if(TARGET PkgConfig::CLASSROOM_TREE_SITTER_C)
  set(CMS_CLASSROOM_TREE_SITTER_C_TARGET PkgConfig::CLASSROOM_TREE_SITTER_C)
else()
  find_library(CLASSROOM_TREE_SITTER_C_LIB NAMES tree-sitter-c REQUIRED)
  find_path(CLASSROOM_TREE_SITTER_C_INCLUDE_DIR NAMES tree_sitter/tree-sitter-c.h REQUIRED)
  add_library(cms_classroom_tree_sitter_c UNKNOWN IMPORTED)
  set_target_properties(cms_classroom_tree_sitter_c PROPERTIES
    IMPORTED_LOCATION "${CLASSROOM_TREE_SITTER_C_LIB}"
    INTERFACE_INCLUDE_DIRECTORIES "${CLASSROOM_TREE_SITTER_C_INCLUDE_DIR}")
  set(CMS_CLASSROOM_TREE_SITTER_C_TARGET cms_classroom_tree_sitter_c)
endif()

add_library(cms_classroom_lib STATIC
  src/event_mesh.cpp
  src/gradebook_timer.cpp
  src/lms_store.cpp
  src/similarity_engine.cpp)
add_library(cms::classroom_lib ALIAS cms_classroom_lib)

target_include_directories(cms_classroom_lib PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:include>")

target_link_libraries(cms_classroom_lib
  PUBLIC cms::wave1_core cms::wave1_db
  PRIVATE
    ${CMS_CLASSROOM_SODIUM_TARGET}
    ${CMS_CLASSROOM_TREE_SITTER_TARGET}
    ${CMS_CLASSROOM_TREE_SITTER_C_TARGET})

target_compile_features(cms_classroom_lib PUBLIC cxx_std_26)
cms_apply_warnings(cms_classroom_lib PRIVATE)
cms_apply_hardening(cms_classroom_lib)
cms_apply_sanitizers(cms_classroom_lib)

if(TARGET cms::rpc AND TARGET cms::proto)
  add_executable(cms_classroom_service
    src/classroom_eligibility.cpp
    src/classroom_service_read.cpp
    src/classroom_service_write.cpp
    src/grpc_util.cpp
    src/service_main.cpp
    src/submission_gateway.cpp)
  set_target_properties(cms_classroom_service PROPERTIES OUTPUT_NAME cms_classroom)
  target_link_libraries(cms_classroom_service PRIVATE cms::classroom_lib cms::rpc cms::proto)
  target_compile_features(cms_classroom_service PRIVATE cxx_std_26)
  cms_apply_warnings(cms_classroom_service PRIVATE)
  cms_apply_hardening(cms_classroom_service)
  cms_apply_sanitizers(cms_classroom_service)
endif()

if(CMS_BUILD_TESTS)
  add_executable(cms_classroom_tests tests/classroom_test.cpp)
  target_link_libraries(cms_classroom_tests PRIVATE cms::classroom_lib)
  target_compile_features(cms_classroom_tests PRIVATE cxx_std_26)
  cms_apply_warnings(cms_classroom_tests PRIVATE)
  cms_apply_hardening(cms_classroom_tests)
  cms_apply_sanitizers(cms_classroom_tests)
  add_test(NAME cms_classroom_tests COMMAND cms_classroom_tests)
  if(DEFINED CMS_LEARN_TEST_ENVIRONMENT)
    set_tests_properties(cms_classroom_tests PROPERTIES ENVIRONMENT "${CMS_LEARN_TEST_ENVIRONMENT}")
  endif()
  if(TARGET cms::rpc AND TARGET cms::proto)
    add_executable(cms_classroom_rpc_test
      tests/classroom_rpc_test.cpp
      src/classroom_eligibility.cpp
      src/classroom_service_read.cpp
      src/classroom_service_write.cpp
      src/grpc_util.cpp
      src/submission_gateway.cpp)
    target_link_libraries(cms_classroom_rpc_test PRIVATE cms::classroom_lib cms::rpc cms::proto)
    target_compile_features(cms_classroom_rpc_test PRIVATE cxx_std_26)
    cms_apply_warnings(cms_classroom_rpc_test PRIVATE)
    cms_apply_hardening(cms_classroom_rpc_test)
    cms_apply_sanitizers(cms_classroom_rpc_test)
    add_test(NAME cms_classroom_rpc_test COMMAND cms_classroom_rpc_test)
    if(DEFINED CMS_LEARN_TEST_ENVIRONMENT)
      set_tests_properties(cms_classroom_rpc_test PROPERTIES ENVIRONMENT "${CMS_LEARN_TEST_ENVIRONMENT}")
    endif()
  endif()
endif()
