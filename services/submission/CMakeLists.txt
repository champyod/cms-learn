find_package(PkgConfig QUIET)

find_package(unofficial-sodium CONFIG QUIET)
if(TARGET unofficial-sodium::sodium)
  set(CMS_SUBMISSION_SODIUM_TARGET unofficial-sodium::sodium)
elseif(PkgConfig_FOUND)
  pkg_check_modules(SUBMISSION_SODIUM REQUIRED IMPORTED_TARGET libsodium)
  set(CMS_SUBMISSION_SODIUM_TARGET PkgConfig::SUBMISSION_SODIUM)
else()
  message(FATAL_ERROR "libsodium not found via unofficial-sodium CONFIG or PkgConfig")
endif()

if(NOT TARGET cms::wave1_db)
  message(STATUS "libpq not found; cms_submission_lib is skipped (install libpq development headers)")
  return()
endif()

add_library(cms_submission_lib STATIC
  src/event_stream.cpp
  src/outbox_relay.cpp
  src/scoring.cpp
  src/submission_store.cpp)
add_library(cms::submission_lib ALIAS cms_submission_lib)

target_include_directories(cms_submission_lib PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/services/judge/include>"
  "$<INSTALL_INTERFACE:include>")

target_link_libraries(cms_submission_lib
  PUBLIC cms::wave1_core cms::wave1_db
  PRIVATE ${CMS_SUBMISSION_SODIUM_TARGET})

target_compile_features(cms_submission_lib PUBLIC cxx_std_26)
cms_apply_warnings(cms_submission_lib PRIVATE)
cms_apply_hardening(cms_submission_lib)
cms_apply_sanitizers(cms_submission_lib)

if(CMS_BUILD_TESTS)
  add_executable(cms_submission_tests tests/submission_test.cpp)
  target_link_libraries(cms_submission_tests PRIVATE cms::submission_lib)
  target_compile_features(cms_submission_tests PRIVATE cxx_std_26)
  cms_apply_warnings(cms_submission_tests PRIVATE)
  cms_apply_hardening(cms_submission_tests)
  cms_apply_sanitizers(cms_submission_tests)
  add_test(NAME cms_submission_tests COMMAND cms_submission_tests)
  if(DEFINED CMS_LEARN_TEST_ENVIRONMENT)
    set_tests_properties(cms_submission_tests PROPERTIES ENVIRONMENT "${CMS_LEARN_TEST_ENVIRONMENT}")
  endif()
endif()
