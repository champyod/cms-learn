find_package(PkgConfig QUIET)

find_package(unofficial-sodium CONFIG QUIET)
if(TARGET unofficial-sodium::sodium)
  set(CMS_JUDGE_SODIUM_TARGET unofficial-sodium::sodium)
elseif(PkgConfig_FOUND)
  pkg_check_modules(JUDGE_SODIUM REQUIRED IMPORTED_TARGET libsodium)
  set(CMS_JUDGE_SODIUM_TARGET PkgConfig::JUDGE_SODIUM)
else()
  message(FATAL_ERROR "libsodium not found via unofficial-sodium CONFIG or PkgConfig")
endif()

find_package(OpenSSL QUIET)
if(TARGET OpenSSL::SSL AND TARGET OpenSSL::Crypto)
  set(CMS_JUDGE_TLS_TARGETS OpenSSL::SSL OpenSSL::Crypto)
elseif(PkgConfig_FOUND)
  pkg_check_modules(JUDGE_OPENSSL REQUIRED IMPORTED_TARGET openssl)
  set(CMS_JUDGE_TLS_TARGETS PkgConfig::JUDGE_OPENSSL)
else()
  message(FATAL_ERROR "OpenSSL not found via find_package or PkgConfig")
endif()

find_package(Threads REQUIRED)

# The judge holds zero database credentials: this target links core, sodium and OpenSSL only, never cms::wave1_db.
add_library(cms_judge_runner_lib STATIC
  src/archive.cpp
  src/cgroup.cpp
  src/handoff.cpp
  src/heartbeat.cpp
  src/job_plan.cpp
  src/kafel.cpp
  src/nats_protocol.cpp
  src/nats_runtime.cpp
  src/nsjail_sandbox.cpp
  src/olympiad.cpp
  src/polyglot.cpp
  src/runtime_config.cpp
  src/s3_bundle.cpp
  src/s3_http.cpp
  src/worker.cpp)
add_library(cms::judge_runner_lib ALIAS cms_judge_runner_lib)

target_include_directories(cms_judge_runner_lib PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:include>")

target_link_libraries(cms_judge_runner_lib
  PUBLIC cms::wave1_core
  PRIVATE ${CMS_JUDGE_SODIUM_TARGET} ${CMS_JUDGE_TLS_TARGETS})

target_compile_features(cms_judge_runner_lib PUBLIC cxx_std_26)
cms_apply_warnings(cms_judge_runner_lib PRIVATE)
cms_apply_hardening(cms_judge_runner_lib)
cms_apply_sanitizers(cms_judge_runner_lib)

add_executable(cms_judge_worker src/worker_main.cpp)
target_link_libraries(cms_judge_worker PRIVATE cms::judge_runner_lib)
target_compile_features(cms_judge_worker PRIVATE cxx_std_26)
cms_apply_warnings(cms_judge_worker PRIVATE)
cms_apply_hardening(cms_judge_worker)
cms_apply_sanitizers(cms_judge_worker)

if(CMS_BUILD_TESTS)
  add_executable(cms_judge_runner_tests tests/judge_runner_test.cpp)
  target_link_libraries(cms_judge_runner_tests PRIVATE cms::judge_runner_lib)
  target_compile_features(cms_judge_runner_tests PRIVATE cxx_std_26)
  target_compile_definitions(cms_judge_runner_tests PRIVATE
    CMS_NSJAIL_DEPLOY_DIR="${CMAKE_SOURCE_DIR}/deploy/nsjail")
  cms_apply_warnings(cms_judge_runner_tests PRIVATE)
  cms_apply_hardening(cms_judge_runner_tests)
  cms_apply_sanitizers(cms_judge_runner_tests)
  add_test(NAME cms_judge_runner_tests COMMAND cms_judge_runner_tests)
  if(DEFINED CMS_LEARN_TEST_ENVIRONMENT)
    set_tests_properties(cms_judge_runner_tests PROPERTIES ENVIRONMENT "${CMS_LEARN_TEST_ENVIRONMENT}")
  endif()

  add_executable(cms_judge_runtime_tests tests/judge_runtime_test.cpp)
  target_link_libraries(cms_judge_runtime_tests PRIVATE cms::judge_runner_lib ${CMS_JUDGE_TLS_TARGETS} Threads::Threads)
  target_compile_features(cms_judge_runtime_tests PRIVATE cxx_std_26)
  target_compile_definitions(cms_judge_runtime_tests PRIVATE
    CMS_NSJAIL_DEPLOY_DIR="${CMAKE_SOURCE_DIR}/deploy/nsjail")
  cms_apply_warnings(cms_judge_runtime_tests PRIVATE)
  cms_apply_hardening(cms_judge_runtime_tests)
  cms_apply_sanitizers(cms_judge_runtime_tests)
  add_test(NAME cms_judge_runtime_tests COMMAND cms_judge_runtime_tests)

  add_executable(cms_judge_telemetry_tests tests/telemetry_test.cpp)
  target_link_libraries(cms_judge_telemetry_tests PRIVATE cms::judge_runner_lib)
  target_compile_features(cms_judge_telemetry_tests PRIVATE cxx_std_26)
  cms_apply_warnings(cms_judge_telemetry_tests PRIVATE)
  cms_apply_hardening(cms_judge_telemetry_tests)
  cms_apply_sanitizers(cms_judge_telemetry_tests)
  add_test(NAME cms_judge_telemetry_tests COMMAND cms_judge_telemetry_tests)
endif()
