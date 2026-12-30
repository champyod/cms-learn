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

find_package(CURL QUIET)
if(TARGET CURL::libcurl)
  set(CMS_AUTH_CURL_TARGET CURL::libcurl)
  set(CMS_AUTH_HAVE_CURL ON)
else()
  set(CMS_AUTH_CURL_TARGET "")
  set(CMS_AUTH_HAVE_CURL OFF)
endif()

add_library(cms_auth_lib STATIC
  src/password_mfa.cpp
  src/session_store.cpp
  src/api_credentials.cpp
  src/oidc_paseto.cpp
  src/accounts.cpp
  src/base64url.cpp
  src/cbor.cpp
  src/challenge_store.cpp
  src/credential_flows.cpp
  src/flow_util.cpp
  src/idempotency.cpp
  src/json_lite.cpp
  src/login_flows.cpp
  src/mint_scope.cpp
  src/oidc_client.cpp
  src/oidc_http_curl.cpp
  src/oidc_jwk.cpp
  src/oidc_jwt.cpp
  src/oidc_flows.cpp
  src/passkey_flows.cpp
  src/san.cpp
  src/seal_config.cpp
  src/uuid.cpp
  src/webauthn_json.cpp)
add_library(cms::auth_lib ALIAS cms_auth_lib)

target_include_directories(cms_auth_lib PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:include>")

target_link_libraries(cms_auth_lib
  PUBLIC cms::wave1_core cms::wave1_db
  PRIVATE ${CMS_AUTH_SODIUM_TARGET} ${CMS_AUTH_OPENSSL_TARGET} ${CMS_AUTH_CURL_TARGET})

if(CMS_AUTH_HAVE_CURL)
  target_compile_definitions(cms_auth_lib PRIVATE CMS_AUTH_HAVE_CURL=1)
endif()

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

if(TARGET cms::rpc)
  add_library(cms_auth_service_lib STATIC
    src/auth_config.cpp
    src/account_cli.cpp
    src/auth_grpc_credentials.cpp
    src/auth_grpc_login.cpp
    src/auth_grpc_sessions.cpp
    src/db_key_source.cpp
    src/grpc_conv.cpp
    src/otlp_runtime.cpp
    src/outbox_relay.cpp
    src/rate_limit.cpp)
  add_library(cms::auth_service_lib ALIAS cms_auth_service_lib)
  target_include_directories(cms_auth_service_lib PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
  target_include_directories(cms_auth_service_lib PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(cms_auth_service_lib
    PUBLIC cms::auth_lib cms::rpc cms::proto
    PRIVATE ${CMS_AUTH_SODIUM_TARGET} ${CMS_AUTH_OPENSSL_TARGET})
  target_compile_features(cms_auth_service_lib PUBLIC cxx_std_26)
  cms_apply_warnings(cms_auth_service_lib PRIVATE)
  cms_apply_hardening(cms_auth_service_lib)
  cms_apply_sanitizers(cms_auth_service_lib)

  add_executable(cms_auth_service src/service_main.cpp)
  set_target_properties(cms_auth_service PROPERTIES OUTPUT_NAME cms_auth)
  target_link_libraries(cms_auth_service PRIVATE cms_auth_service_lib)
  target_compile_features(cms_auth_service PRIVATE cxx_std_26)
  cms_apply_warnings(cms_auth_service PRIVATE)
  cms_apply_hardening(cms_auth_service)
  cms_apply_sanitizers(cms_auth_service)

  if(CMS_BUILD_TESTS)
    add_executable(cms_auth_service_tests tests/auth_service_test.cpp)
    target_link_libraries(cms_auth_service_tests
      PRIVATE cms_auth_service_lib ${CMS_AUTH_SODIUM_TARGET} ${CMS_AUTH_OPENSSL_TARGET})
    target_include_directories(cms_auth_service_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(cms_auth_service_tests PRIVATE cxx_std_26)
    cms_apply_warnings(cms_auth_service_tests PRIVATE)
    cms_apply_hardening(cms_auth_service_tests)
    cms_apply_sanitizers(cms_auth_service_tests)
    add_test(NAME cms_auth_service_tests COMMAND cms_auth_service_tests)
    if(DEFINED CMS_LEARN_TEST_ENVIRONMENT)
      set_tests_properties(cms_auth_service_tests PROPERTIES ENVIRONMENT
        "${CMS_LEARN_TEST_ENVIRONMENT}")
    endif()
  endif()
endif()
