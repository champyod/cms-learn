find_package(PkgConfig QUIET)
find_package(unofficial-sodium CONFIG QUIET)
if(TARGET unofficial-sodium::sodium)
  set(CMS_GATEWAY_SODIUM_TARGET unofficial-sodium::sodium)
elseif(PkgConfig_FOUND)
  pkg_check_modules(GATEWAY_SODIUM REQUIRED IMPORTED_TARGET libsodium)
  set(CMS_GATEWAY_SODIUM_TARGET PkgConfig::GATEWAY_SODIUM)
else()
  message(FATAL_ERROR "libsodium not found via unofficial-sodium CONFIG or PkgConfig")
endif()

add_library(cms_gateway_components STATIC
  src/api.cpp
  src/client_ip.cpp
  src/components.cpp
  src/csp.cpp
  src/fakes.cpp
  src/html.cpp
  src/judge_bridge.cpp
  src/json.cpp
  src/messages.cpp
  src/pages_admin.cpp
  src/pages_auth.cpp
  src/pages_classroom.cpp
  src/pages_learning.cpp
  src/routes.cpp
  src/routes_api.cpp
  src/routes_auth.cpp
  src/routes_pages.cpp
  src/sse.cpp
  src/task_cache.cpp
  src/unavailable.cpp
  src/url.cpp
  src/worker_pool.cpp)
add_library(cms::gateway_components ALIAS cms_gateway_components)

target_include_directories(cms_gateway_components PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:include>")
target_link_libraries(cms_gateway_components PUBLIC cms::core PRIVATE ${CMS_GATEWAY_SODIUM_TARGET})
target_compile_features(cms_gateway_components PUBLIC cxx_std_26)
cms_apply_warnings(cms_gateway_components PRIVATE)
cms_apply_hardening(cms_gateway_components)
cms_apply_sanitizers(cms_gateway_components)

add_executable(cms_gateway_solver_html src/solver_html_main.cpp)
target_link_libraries(cms_gateway_solver_html PRIVATE cms::gateway_components)
target_compile_definitions(cms_gateway_solver_html PRIVATE
  CMS_GATEWAY_WEB_ROOT="${CMAKE_SOURCE_DIR}/web")
target_compile_features(cms_gateway_solver_html PRIVATE cxx_std_26)
cms_apply_warnings(cms_gateway_solver_html PRIVATE)
cms_apply_hardening(cms_gateway_solver_html)
cms_apply_sanitizers(cms_gateway_solver_html)

if(CMS_BUILD_TESTS)
  add_executable(cms_gateway_components_tests tests/components_test.cpp)
  target_link_libraries(cms_gateway_components_tests PRIVATE cms::gateway_components)
  target_compile_definitions(cms_gateway_components_tests PRIVATE
    CMS_GATEWAY_WEB_ROOT="${CMAKE_SOURCE_DIR}/web")
  target_compile_features(cms_gateway_components_tests PRIVATE cxx_std_26)
  cms_apply_warnings(cms_gateway_components_tests PRIVATE)
  cms_apply_hardening(cms_gateway_components_tests)
  cms_apply_sanitizers(cms_gateway_components_tests)
  add_test(NAME cms_gateway_components_tests COMMAND cms_gateway_components_tests)
endif()

# Live gRPC backend: built when the shared proto/rpc foundation is available.
if(TARGET cms::proto AND TARGET cms::rpc)
  add_library(cms_gateway_live STATIC
    src/grpc_async.cpp
    src/live.cpp
    src/live_common.cpp
    src/live_auth.cpp
    src/live_bank.cpp
    src/live_classroom.cpp
    src/live_submission.cpp
    src/live_admin.cpp
    src/live_judge.cpp
    src/live_control.cpp)
  add_library(cms::gateway_live ALIAS cms_gateway_live)
  target_include_directories(cms_gateway_live PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
  target_include_directories(cms_gateway_live PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src")
  target_link_libraries(cms_gateway_live PUBLIC cms::gateway_components cms::proto cms::rpc)
  target_compile_features(cms_gateway_live PUBLIC cxx_std_26)
  cms_apply_warnings(cms_gateway_live PRIVATE)
  cms_apply_hardening(cms_gateway_live)
  cms_apply_sanitizers(cms_gateway_live)

  if(CMS_BUILD_TESTS)
    add_executable(cms_gateway_live_tests tests/live_test.cpp)
    target_link_libraries(cms_gateway_live_tests PRIVATE cms::gateway_live)
    target_include_directories(cms_gateway_live_tests PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    target_compile_features(cms_gateway_live_tests PRIVATE cxx_std_26)
    cms_apply_warnings(cms_gateway_live_tests PRIVATE)
    cms_apply_hardening(cms_gateway_live_tests)
    cms_apply_sanitizers(cms_gateway_live_tests)
    add_test(NAME cms_gateway_live_tests COMMAND cms_gateway_live_tests)
  endif()
  message(STATUS "gateway: proto/rpc foundation found; building live gRPC backend")
endif()

# Drogon is optional: the standalone image ships the pure typed-HTML library and tests without it.
# The HTTP server links the Drogon archive directly and deliberately excludes PostgreSQL/libpq.
find_path(CMS_GATEWAY_DROGON_INCLUDE_DIR NAMES drogon/drogon.h)
find_library(CMS_GATEWAY_DROGON_LIBRARY NAMES drogon)

if(CMS_GATEWAY_DROGON_INCLUDE_DIR AND CMS_GATEWAY_DROGON_LIBRARY)
  get_filename_component(CMS_GATEWAY_DROGON_LIB_DIR "${CMS_GATEWAY_DROGON_LIBRARY}" DIRECTORY)
  find_library(CMS_GATEWAY_TRANTOR_LIBRARY NAMES trantor HINTS "${CMS_GATEWAY_DROGON_LIB_DIR}")
  find_library(CMS_GATEWAY_JSONCPP_LIBRARY NAMES jsoncpp HINTS "${CMS_GATEWAY_DROGON_LIB_DIR}")
  find_path(CMS_GATEWAY_JSONCPP_INCLUDE_DIR NAMES json/json.h PATH_SUFFIXES jsoncpp)
  find_library(CMS_GATEWAY_UUID_LIBRARY NAMES uuid HINTS "${CMS_GATEWAY_DROGON_LIB_DIR}")
  find_library(CMS_GATEWAY_BROTLI_DEC_LIBRARY NAMES brotlidec HINTS "${CMS_GATEWAY_DROGON_LIB_DIR}")
  find_library(CMS_GATEWAY_BROTLI_ENC_LIBRARY NAMES brotlienc HINTS "${CMS_GATEWAY_DROGON_LIB_DIR}")
  find_library(CMS_GATEWAY_BROTLI_COMMON_LIBRARY NAMES brotlicommon HINTS "${CMS_GATEWAY_DROGON_LIB_DIR}")
  find_library(CMS_GATEWAY_ZLIB_LIBRARY NAMES z HINTS "${CMS_GATEWAY_DROGON_LIB_DIR}")
  find_library(CMS_GATEWAY_SSL_LIBRARY NAMES ssl HINTS "${CMS_GATEWAY_DROGON_LIB_DIR}")
  find_library(CMS_GATEWAY_CRYPTO_LIBRARY NAMES crypto HINTS "${CMS_GATEWAY_DROGON_LIB_DIR}")
  find_library(CMS_GATEWAY_CARES_LIBRARY NAMES cares HINTS "${CMS_GATEWAY_DROGON_LIB_DIR}")
  find_package(Threads REQUIRED)

  set(CMS_GATEWAY_DROGON_LIBS
    "${CMS_GATEWAY_DROGON_LIBRARY}"
    "${CMS_GATEWAY_TRANTOR_LIBRARY}"
    "${CMS_GATEWAY_JSONCPP_LIBRARY}"
    "${CMS_GATEWAY_UUID_LIBRARY}"
    "${CMS_GATEWAY_BROTLI_DEC_LIBRARY}"
    "${CMS_GATEWAY_BROTLI_ENC_LIBRARY}"
    "${CMS_GATEWAY_BROTLI_COMMON_LIBRARY}"
    "${CMS_GATEWAY_ZLIB_LIBRARY}"
    "${CMS_GATEWAY_SSL_LIBRARY}"
    "${CMS_GATEWAY_CRYPTO_LIBRARY}"
    "${CMS_GATEWAY_CARES_LIBRARY}"
    Threads::Threads
    ${CMAKE_DL_LIBS})

  if(CMS_GATEWAY_TRANTOR_LIBRARY AND CMS_GATEWAY_JSONCPP_LIBRARY AND CMS_GATEWAY_UUID_LIBRARY
     AND CMS_GATEWAY_BROTLI_DEC_LIBRARY AND CMS_GATEWAY_BROTLI_ENC_LIBRARY
     AND CMS_GATEWAY_BROTLI_COMMON_LIBRARY AND CMS_GATEWAY_ZLIB_LIBRARY
     AND CMS_GATEWAY_SSL_LIBRARY AND CMS_GATEWAY_CRYPTO_LIBRARY
     AND CMS_GATEWAY_CARES_LIBRARY)
    add_library(cms_gateway_drogon STATIC src/drogon_gateway.cpp)
    target_include_directories(cms_gateway_drogon PUBLIC
      "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
    target_include_directories(cms_gateway_drogon SYSTEM PRIVATE
      "${CMS_GATEWAY_DROGON_INCLUDE_DIR}"
      "${CMS_GATEWAY_JSONCPP_INCLUDE_DIR}")
    target_link_libraries(cms_gateway_drogon
      PUBLIC cms::gateway_components
      PRIVATE cms::wave1_core ${CMS_GATEWAY_DROGON_LIBS})
    target_compile_features(cms_gateway_drogon PUBLIC cxx_std_26)
    cms_apply_warnings(cms_gateway_drogon PRIVATE)
    cms_apply_hardening(cms_gateway_drogon)
    cms_apply_sanitizers(cms_gateway_drogon)

    add_executable(cms_gateway_server src/server_main.cpp src/drogon_no_orm.cpp)
    target_link_libraries(cms_gateway_server PRIVATE cms_gateway_drogon ${CMS_GATEWAY_DROGON_LIBS})
    if(TARGET cms_gateway_live)
      target_link_libraries(cms_gateway_server PRIVATE cms_gateway_live)
      target_compile_definitions(cms_gateway_server PRIVATE CMS_GATEWAY_HAS_LIVE=1)
    endif()
    target_include_directories(cms_gateway_server SYSTEM PRIVATE "${CMS_GATEWAY_DROGON_INCLUDE_DIR}")
    target_include_directories(cms_gateway_server SYSTEM PRIVATE "${CMS_GATEWAY_JSONCPP_INCLUDE_DIR}")
    target_compile_features(cms_gateway_server PRIVATE cxx_std_26)
    cms_apply_warnings(cms_gateway_server PRIVATE)
    cms_apply_hardening(cms_gateway_server)
    cms_apply_sanitizers(cms_gateway_server)

    if(CMS_BUILD_TESTS)
      add_executable(cms_gateway_drogon_tests tests/drogon_test.cpp src/drogon_no_orm.cpp)
      target_link_libraries(cms_gateway_drogon_tests
        PRIVATE cms_gateway_drogon cms::gateway_components ${CMS_GATEWAY_DROGON_LIBS})
      target_include_directories(cms_gateway_drogon_tests SYSTEM PRIVATE
        "${CMS_GATEWAY_DROGON_INCLUDE_DIR}"
        "${CMS_GATEWAY_JSONCPP_INCLUDE_DIR}")
      target_include_directories(cms_gateway_drogon_tests PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/src")
      target_compile_definitions(cms_gateway_drogon_tests PRIVATE
        CMS_GATEWAY_WEB_ROOT="${CMAKE_SOURCE_DIR}/web")
      target_compile_features(cms_gateway_drogon_tests PRIVATE cxx_std_26)
      cms_apply_warnings(cms_gateway_drogon_tests PRIVATE)
      cms_apply_hardening(cms_gateway_drogon_tests)
      cms_apply_sanitizers(cms_gateway_drogon_tests)
      add_test(NAME cms_gateway_drogon_tests COMMAND cms_gateway_drogon_tests)
    endif()
    message(STATUS "gateway: Drogon found; building HTTP server and route tests (no libpq)")
  else()
    message(STATUS "gateway: Drogon found but companion libraries are incomplete; HTTP server skipped")
  endif()
else()
  message(STATUS "gateway: Drogon not found; pure HTML components and tests built, HTTP server skipped")
endif()
