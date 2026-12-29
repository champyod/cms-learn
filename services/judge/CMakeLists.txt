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

# Legacy judge authoring/worker library and tools kept for the retired monolith gates (ADR 0092).
add_library(cms_judge_verdict STATIC
  legacy/src/verdict.cpp
  legacy/src/manifest.cpp
  legacy/src/supervisor.cpp
  legacy/src/verify.cpp
  legacy/src/generate.cpp
  legacy/src/promote.cpp
  legacy/src/child_watch.cpp
  legacy/src/run.cpp)
add_library(cms::judge_verdict ALIAS cms_judge_verdict)

target_include_directories(cms_judge_verdict PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/legacy/include>")
target_link_libraries(cms_judge_verdict PUBLIC cms::core ${CMS_JUDGE_SODIUM_TARGET})
cms_apply_warnings(cms_judge_verdict PUBLIC)
cms_apply_hardening(cms_judge_verdict)
cms_apply_sanitizers(cms_judge_verdict)

if(TARGET cms::db)
  add_library(cms_legacy_judge_worker STATIC legacy/src/worker.cpp)
  add_library(cms::legacy_judge_worker ALIAS cms_legacy_judge_worker)
  target_link_libraries(cms_legacy_judge_worker PUBLIC cms::judge_verdict cms::db cms::db_drogon)
  cms_apply_warnings(cms_legacy_judge_worker PRIVATE)
  cms_apply_hardening(cms_legacy_judge_worker)
  cms_apply_sanitizers(cms_legacy_judge_worker)

  add_executable(cms_judge_run legacy/src/run_main.cpp)
  target_link_libraries(cms_judge_run PRIVATE cms::legacy_judge_worker cms::db_drogon)
  cms_apply_warnings(cms_judge_run PRIVATE)
  cms_apply_hardening(cms_judge_run)
  cms_apply_sanitizers(cms_judge_run)
endif()

add_executable(cms_verify_task legacy/src/verify_main.cpp)
target_link_libraries(cms_verify_task PRIVATE cms::judge_verdict)
cms_apply_warnings(cms_verify_task PRIVATE)
cms_apply_hardening(cms_verify_task)
cms_apply_sanitizers(cms_verify_task)

add_executable(cms_generate_task legacy/src/generate_main.cpp)
target_link_libraries(cms_generate_task PRIVATE cms::judge_verdict)
cms_apply_warnings(cms_generate_task PRIVATE)
cms_apply_hardening(cms_generate_task)
cms_apply_sanitizers(cms_generate_task)

if(TARGET cms::db)
  add_library(cms_judge_promote_sql STATIC legacy/src/promote_sql.cpp)
  add_library(cms::judge_promote_sql ALIAS cms_judge_promote_sql)
  target_link_libraries(cms_judge_promote_sql PUBLIC cms::judge_verdict cms::db cms::db_drogon)
  cms_apply_warnings(cms_judge_promote_sql PRIVATE)
  cms_apply_hardening(cms_judge_promote_sql)
  cms_apply_sanitizers(cms_judge_promote_sql)

  if(TARGET cms::db_drogon)
    add_executable(cms_promote_task legacy/src/promote_main.cpp)
    target_link_libraries(cms_promote_task PRIVATE cms::judge_promote_sql cms::db_drogon)
    cms_apply_warnings(cms_promote_task PRIVATE)
    cms_apply_hardening(cms_promote_task)
    cms_apply_sanitizers(cms_promote_task)
  endif()
endif()

add_executable(cms_checker_token legacy/checkers/token.cpp)
target_include_directories(cms_checker_token SYSTEM PRIVATE
  "${CMAKE_CURRENT_SOURCE_DIR}/legacy/third_party")
cms_apply_warnings(cms_checker_token PRIVATE)
target_compile_options(cms_checker_token PRIVATE "$<$<CXX_COMPILER_ID:GNU>:-Wno-error=maybe-uninitialized>")
cms_apply_hardening(cms_checker_token)
cms_apply_sanitizers(cms_checker_token)

if(CMS_BUILD_TESTS)
  find_package(Catch2 3 CONFIG QUIET)
  if(Catch2_FOUND)
    set(cms_legacy_stub_dir "${CMAKE_CURRENT_BINARY_DIR}/stubs")
    file(COPY "${CMAKE_CURRENT_SOURCE_DIR}/legacy/tests/stubs/" DESTINATION "${cms_legacy_stub_dir}")
    file(CHMOD_RECURSE "${cms_legacy_stub_dir}" PERMISSIONS
      OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)

    add_executable(cms_judge_verdict_tests legacy/tests/verdict_test.cpp)
    target_link_libraries(cms_judge_verdict_tests PRIVATE cms::judge_verdict Catch2::Catch2WithMain)
    target_compile_definitions(cms_judge_verdict_tests PRIVATE
      CMS_CHECKER_DIR="${cms_legacy_stub_dir}")
    cms_apply_warnings(cms_judge_verdict_tests PRIVATE)
    cms_apply_hardening(cms_judge_verdict_tests)
    cms_apply_sanitizers(cms_judge_verdict_tests)
    catch_discover_tests(cms_judge_verdict_tests)

    add_executable(cms_judge_run_tests legacy/tests/run_test.cpp)
    target_link_libraries(cms_judge_run_tests PRIVATE cms::judge_verdict Catch2::Catch2WithMain)
    cms_apply_warnings(cms_judge_run_tests PRIVATE)
    cms_apply_hardening(cms_judge_run_tests)
    cms_apply_sanitizers(cms_judge_run_tests)
    catch_discover_tests(cms_judge_run_tests)

    add_executable(cms_judge_verify_tests legacy/tests/verify_test.cpp)
    target_link_libraries(cms_judge_verify_tests PRIVATE cms::judge_verdict Catch2::Catch2WithMain)
    cms_apply_warnings(cms_judge_verify_tests PRIVATE)
    cms_apply_hardening(cms_judge_verify_tests)
    cms_apply_sanitizers(cms_judge_verify_tests)
    catch_discover_tests(cms_judge_verify_tests)

    add_executable(cms_judge_supervisor_tests legacy/tests/supervisor_test.cpp)
    target_link_libraries(cms_judge_supervisor_tests PRIVATE cms::judge_verdict
                                                           Catch2::Catch2WithMain)
    target_compile_definitions(cms_judge_supervisor_tests PRIVATE
      CMS_STUB_DIR="${cms_legacy_stub_dir}")
    cms_apply_warnings(cms_judge_supervisor_tests PRIVATE)
    cms_apply_hardening(cms_judge_supervisor_tests)
    cms_apply_sanitizers(cms_judge_supervisor_tests)
    catch_discover_tests(cms_judge_supervisor_tests)

    add_executable(cms_judge_promote_tests legacy/tests/promote_test.cpp)
    target_link_libraries(cms_judge_promote_tests PRIVATE cms::judge_verdict Catch2::Catch2WithMain)
    cms_apply_warnings(cms_judge_promote_tests PRIVATE)
    cms_apply_hardening(cms_judge_promote_tests)
    cms_apply_sanitizers(cms_judge_promote_tests)
    catch_discover_tests(cms_judge_promote_tests)

    if(TARGET cms::judge_promote_sql AND TARGET cms::db_drogon)
      add_executable(cms_judge_promote_sql_tests legacy/tests/promote_sql_test.cpp)
      target_link_libraries(cms_judge_promote_sql_tests PRIVATE cms::judge_promote_sql cms::db_drogon
                                                                 Catch2::Catch2WithMain)
      cms_apply_warnings(cms_judge_promote_sql_tests PRIVATE)
      cms_apply_hardening(cms_judge_promote_sql_tests)
      cms_apply_sanitizers(cms_judge_promote_sql_tests)
      catch_discover_tests(cms_judge_promote_sql_tests)
    endif()

    if(TARGET cms::legacy_judge_worker AND TARGET cms::db_drogon)
      add_executable(cms_judge_worker_tests legacy/tests/worker_test.cpp)
      target_link_libraries(cms_judge_worker_tests PRIVATE cms::legacy_judge_worker cms::db_drogon
                                                             Catch2::Catch2WithMain)
      cms_apply_warnings(cms_judge_worker_tests PRIVATE)
      cms_apply_hardening(cms_judge_worker_tests)
      cms_apply_sanitizers(cms_judge_worker_tests)
      catch_discover_tests(cms_judge_worker_tests)
    endif()

    add_test(
      NAME judge_token_checker
      COMMAND bash "${CMAKE_CURRENT_SOURCE_DIR}/legacy/tests/token_checker_test.sh"
              "$<TARGET_FILE:cms_checker_token>")
  endif()
endif()
