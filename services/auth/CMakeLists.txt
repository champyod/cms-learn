find_package(PkgConfig QUIET)

find_package(unofficial-sodium CONFIG QUIET)
if(TARGET unofficial-sodium::sodium)
  set(CMS_AUTH_SODIUM_TARGET unofficial-sodium::sodium)
elseif(PkgConfig_FOUND)
  pkg_check_modules(AUTH_SODIUM REQUIRED IMPORTED_TARGET libsodium)
  set(CMS_AUTH_SODIUM_TARGET PkgConfig::AUTH_SODIUM)
else()
  message(FATAL_ERROR "libsodium not found via unofficial-sodium CONFIG or PkgConfig")
endif()

find_package(OpenSSL CONFIG QUIET)
if(NOT TARGET OpenSSL::Crypto)
  find_package(OpenSSL QUIET)
endif()
if(TARGET OpenSSL::Crypto)
  set(CMS_AUTH_OPENSSL_TARGET OpenSSL::Crypto)
elseif(PkgConfig_FOUND)
  pkg_check_modules(AUTH_OPENSSL REQUIRED IMPORTED_TARGET openssl)
  set(CMS_AUTH_OPENSSL_TARGET PkgConfig::AUTH_OPENSSL)
else()
  message(FATAL_ERROR "OpenSSL Crypto not found via CONFIG or PkgConfig")
endif()

add_library(cms_auth_lib STATIC
  src/password_mfa.cpp
  src/session_store.cpp
  src/api_credentials.cpp
  src/oidc_paseto.cpp)
add_library(cms::auth_lib ALIAS cms_auth_lib)

target_include_directories(cms_auth_lib PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:include>")

target_link_libraries(cms_auth_lib
  PUBLIC cms::wave1_core cms::wave1_db
  PRIVATE ${CMS_AUTH_SODIUM_TARGET} ${CMS_AUTH_OPENSSL_TARGET})

target_compile_features(cms_auth_lib PUBLIC cxx_std_26)
cms_apply_warnings(cms_auth_lib PRIVATE)
cms_apply_hardening(cms_auth_lib)
cms_apply_sanitizers(cms_auth_lib)

if(CMS_BUILD_TESTS)
  add_executable(cms_auth_tests tests/auth_test.cpp)
  target_link_libraries(cms_auth_tests
    PRIVATE cms::auth_lib ${CMS_AUTH_SODIUM_TARGET} ${CMS_AUTH_OPENSSL_TARGET})
  target_compile_features(cms_auth_tests PRIVATE cxx_std_26)
  cms_apply_warnings(cms_auth_tests PRIVATE)
  cms_apply_hardening(cms_auth_tests)
  cms_apply_sanitizers(cms_auth_tests)

  add_test(NAME cms_auth_tests COMMAND cms_auth_tests)
  if(DEFINED CMS_LEARN_TEST_ENVIRONMENT)
    set_tests_properties(cms_auth_tests PROPERTIES ENVIRONMENT "${CMS_LEARN_TEST_ENVIRONMENT}")
  endif()
endif()
