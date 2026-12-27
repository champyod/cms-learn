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

find_package(OpenSSL QUIET)
if(TARGET OpenSSL::SSL AND TARGET OpenSSL::Crypto)
  set(CMS_SUBMISSION_TLS_TARGETS OpenSSL::SSL OpenSSL::Crypto)
elseif(PkgConfig_FOUND)
  pkg_check_modules(SUBMISSION_OPENSSL REQUIRED IMPORTED_TARGET openssl)
  set(CMS_SUBMISSION_TLS_TARGETS PkgConfig::SUBMISSION_OPENSSL)
else()
  message(FATAL_ERROR "OpenSSL not found via find_package or PkgConfig")
endif()

find_package(Threads REQUIRED)

if(NOT TARGET cms::wave1_db)
  message(STATUS "libpq not found; cms_submission_lib is skipped (install libpq development headers)")
  return()
endif()

add_library(cms_submission_lib STATIC
  src/event_stream.cpp
  src/outbox_relay.cpp
  src/scoring.cpp
  src/submission_store.cpp
  src/s3_source_store.cpp
  src/nats_wire.cpp
  src/nats_socket.cpp
  src/nats_transport.cpp
  src/judge_stream.cpp)
add_library(cms::submission_lib ALIAS cms_submission_lib)

target_include_directories(cms_submission_lib PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/services/judge/include>"
  "$<INSTALL_INTERFACE:include>")

target_link_libraries(cms_submission_lib
  PUBLIC cms::wave1_core cms::wave1_db
  PRIVATE ${CMS_SUBMISSION_SODIUM_TARGET} ${CMS_SUBMISSION_TLS_TARGETS} Threads::Threads)

target_compile_features(cms_submission_lib PUBLIC cxx_std_26)
cms_apply_warnings(cms_submission_lib PRIVATE)
cms_apply_hardening(cms_submission_lib)
cms_apply_sanitizers(cms_submission_lib)

if(TARGET cms::rpc AND TARGET cms::proto)
  add_library(cms_submission_grpc STATIC
    src/service.cpp
    src/service_clients.cpp)
  add_library(cms::submission_grpc ALIAS cms_submission_grpc)
  target_include_directories(cms_submission_grpc PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:include>")
  target_link_libraries(cms_submission_grpc PUBLIC cms::submission_lib cms::rpc cms::proto cms::wave1_db)
  target_compile_features(cms_submission_grpc PUBLIC cxx_std_26)
  cms_apply_warnings(cms_submission_grpc PRIVATE)
  cms_apply_hardening(cms_submission_grpc)
  cms_apply_sanitizers(cms_submission_grpc)

  add_executable(cms_submission_service src/service_main.cpp)
  set_target_properties(cms_submission_service PROPERTIES OUTPUT_NAME cms_submission)
  target_link_libraries(cms_submission_service PRIVATE cms::submission_grpc Threads::Threads)
  target_compile_features(cms_submission_service PRIVATE cxx_std_26)
  cms_apply_warnings(cms_submission_service PRIVATE)
  cms_apply_hardening(cms_submission_service)
  cms_apply_sanitizers(cms_submission_service)
endif()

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

  add_executable(cms_submission_backing_tests tests/backing_test.cpp)
  target_link_libraries(cms_submission_backing_tests PRIVATE cms::submission_lib Threads::Threads
                        ${CMS_SUBMISSION_TLS_TARGETS})
  target_compile_features(cms_submission_backing_tests PRIVATE cxx_std_26)
  cms_apply_warnings(cms_submission_backing_tests PRIVATE)
  cms_apply_hardening(cms_submission_backing_tests)
  cms_apply_sanitizers(cms_submission_backing_tests)
  add_test(NAME cms_submission_backing_tests COMMAND cms_submission_backing_tests)
  if(DEFINED CMS_LEARN_TEST_ENVIRONMENT)
    set_tests_properties(cms_submission_backing_tests PROPERTIES ENVIRONMENT "${CMS_LEARN_TEST_ENVIRONMENT}")
  endif()

  if(TARGET cms::submission_grpc)
    add_executable(cms_submission_service_tests tests/service_test.cpp)
    target_link_libraries(cms_submission_service_tests PRIVATE cms::submission_grpc Threads::Threads)
    target_compile_features(cms_submission_service_tests PRIVATE cxx_std_26)
    cms_apply_warnings(cms_submission_service_tests PRIVATE)
    cms_apply_hardening(cms_submission_service_tests)
    cms_apply_sanitizers(cms_submission_service_tests)
    add_test(NAME cms_submission_service_tests COMMAND cms_submission_service_tests)
    if(DEFINED CMS_LEARN_TEST_ENVIRONMENT)
      set_tests_properties(cms_submission_service_tests PROPERTIES ENVIRONMENT "${CMS_LEARN_TEST_ENVIRONMENT}")
    endif()
  endif()
endif()
