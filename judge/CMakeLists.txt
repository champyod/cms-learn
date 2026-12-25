# The judge is its own component because it is the only part of the system that runs untrusted code: it
# must build and be gated without the HTTP service, and it must never link back into it.

add_library(cms_judge_verdict STATIC src/verdict.cpp src/manifest.cpp src/supervisor.cpp
                                 src/verify.cpp src/generate.cpp src/promote.cpp
                                 src/child_watch.cpp src/run.cpp)
add_library(cms::judge_verdict ALIAS cms_judge_verdict)

target_include_directories(cms_judge_verdict PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
# Verification hashes every case, so the judge needs a digest the same way the bank does.
find_package(unofficial-sodium CONFIG REQUIRED)
target_link_libraries(cms_judge_verdict PUBLIC cms::core unofficial-sodium::sodium)
cms_apply_warnings(cms_judge_verdict PUBLIC)
cms_apply_hardening(cms_judge_verdict)
cms_apply_sanitizers(cms_judge_verdict)

# The claim is the judge's only write to the database, and it is its own target so a build without the
# sqlpp23 headers can still verify tasks: the claim is absent rather than present and unlinked.
if(TARGET cms::db)
  add_library(cms_legacy_judge_worker STATIC src/worker.cpp)
  add_library(cms::legacy_judge_worker ALIAS cms_legacy_judge_worker)
  target_link_libraries(cms_legacy_judge_worker PUBLIC cms::judge_verdict cms::db)
  cms_apply_warnings(cms_legacy_judge_worker PRIVATE)
  cms_apply_hardening(cms_legacy_judge_worker)
  cms_apply_sanitizers(cms_legacy_judge_worker)

  # One invocation claims one row, judges it and finishes it: the process the worker loop runs.
  add_executable(cms_judge_run src/run_main.cpp)
  target_link_libraries(cms_judge_run PRIVATE cms::legacy_judge_worker cms::db_drogon)
  cms_apply_warnings(cms_judge_run PRIVATE)
  cms_apply_hardening(cms_judge_run)
  cms_apply_sanitizers(cms_judge_run)
endif()

# The verifier is the one code path CI and an author both run, so a manifest cannot describe cases that
# were checked by a different rule than the judge applies.
add_executable(cms_verify_task src/verify_main.cpp)
target_link_libraries(cms_verify_task PRIVATE cms::judge_verdict)
cms_apply_warnings(cms_verify_task PRIVATE)
cms_apply_hardening(cms_verify_task)
cms_apply_sanitizers(cms_verify_task)

add_executable(cms_generate_task src/generate_main.cpp)
target_link_libraries(cms_generate_task PRIVATE cms::judge_verdict)
cms_apply_warnings(cms_generate_task PRIVATE)
cms_apply_hardening(cms_generate_task)
cms_apply_sanitizers(cms_generate_task)

# The publisher decides a publish on a certificate row, so it is a database path like the claim: the one read is
# its own library, and the target exists only where the connector does, or a build without sqlpp23 could not link.
if(TARGET cms::db)
  add_library(cms_judge_promote_sql STATIC src/promote_sql.cpp)
  add_library(cms::judge_promote_sql ALIAS cms_judge_promote_sql)
  target_link_libraries(cms_judge_promote_sql PUBLIC cms::judge_verdict cms::db)
  cms_apply_warnings(cms_judge_promote_sql PRIVATE)
  cms_apply_hardening(cms_judge_promote_sql)
  cms_apply_sanitizers(cms_judge_promote_sql)

  if(TARGET cms::db_drogon)
    add_executable(cms_promote_task src/promote_main.cpp)
    target_link_libraries(cms_promote_task PRIVATE cms::judge_promote_sql cms::db_drogon)
    cms_apply_warnings(cms_promote_task PRIVATE)
    cms_apply_hardening(cms_promote_task)
    cms_apply_sanitizers(cms_promote_task)
  endif()
endif()

# The checkers are separate executables because that is how they run: one process per case, arguments
# (input, output, answer), verdict on standard error.
add_executable(cms_checker_token checkers/token.cpp)
# testlib is a third-party header under a licence this project does not own; its warnings are not ours to
# fix, so it is included as a system header — once, as a system one: a second plain -I would win over the
# -isystem and put its warnings back under -Werror.
target_include_directories(cms_checker_token SYSTEM PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/third_party")
cms_apply_warnings(cms_checker_token PRIVATE)
# gcc 16.2.0 reports a maybe-uninitialized warning from testlib.h itself, and testlib is not ours to fix;
# the checker keeps every other warning as an error. The option is gcc-only: clang spells the same warning
# differently, and the analysis pass (clang-tidy) must not be handed an option it cannot parse.
target_compile_options(cms_checker_token PRIVATE "$<$<CXX_COMPILER_ID:GNU>:-Wno-error=maybe-uninitialized>")
cms_apply_hardening(cms_checker_token)
cms_apply_sanitizers(cms_checker_token)

if(CMS_BUILD_TESTS)
  add_subdirectory(tests)
endif()
