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
  src/glicko2.cpp
  src/mathml_sanitizer.cpp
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
endif()
