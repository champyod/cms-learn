# The core owns policy types and one client that speaks to the object store. Everything else stays out:
# no HTTP framework, no database driver, no logging backend, so a component that only wants the error and
# capability vocabulary links the header-only library and nothing else.
add_library(cms_core INTERFACE)
add_library(cms::core ALIAS cms_core)

find_package(PkgConfig QUIET)

find_package(unofficial-sodium CONFIG QUIET)
if(TARGET unofficial-sodium::sodium)
  set(CMS_SODIUM_TARGET unofficial-sodium::sodium)
elseif(PkgConfig_FOUND)
  pkg_check_modules(SODIUM REQUIRED IMPORTED_TARGET libsodium)
  set(CMS_SODIUM_TARGET PkgConfig::SODIUM)
else()
  message(FATAL_ERROR "libsodium not found via unofficial-sodium CONFIG or PkgConfig")
endif()

find_package(spdlog CONFIG QUIET)
if(TARGET spdlog::spdlog)
  set(CMS_SPDLOG_TARGET spdlog::spdlog)
elseif(PkgConfig_FOUND)
  pkg_check_modules(SPDLOG REQUIRED IMPORTED_TARGET spdlog)
  set(CMS_SPDLOG_TARGET PkgConfig::SPDLOG)
else()
  message(FATAL_ERROR "spdlog not found via spdlog CONFIG or PkgConfig")
endif()

find_package(OpenSSL CONFIG QUIET)
if(NOT TARGET OpenSSL::SSL OR NOT TARGET OpenSSL::Crypto)
  find_package(OpenSSL QUIET COMPONENTS SSL Crypto)
endif()
if(TARGET OpenSSL::SSL AND TARGET OpenSSL::Crypto)
  set(CMS_OPENSSL_TARGET OpenSSL::Crypto)
  set(CMS_OPENSSL_SSL_TARGET OpenSSL::SSL OpenSSL::Crypto)
elseif(PkgConfig_FOUND)
  pkg_check_modules(OPENSSL REQUIRED IMPORTED_TARGET openssl)
  set(CMS_OPENSSL_TARGET PkgConfig::OPENSSL)
  set(CMS_OPENSSL_SSL_TARGET PkgConfig::OPENSSL)
else()
  message(FATAL_ERROR "OpenSSL SSL/Crypto not found via OpenSSL CONFIG or PkgConfig")
endif()

find_package(CURL QUIET)
if(TARGET CURL::libcurl)
  set(CMS_CURL_TARGET CURL::libcurl)
elseif(PkgConfig_FOUND)
  pkg_check_modules(LIBCURL REQUIRED IMPORTED_TARGET libcurl)
  set(CMS_CURL_TARGET PkgConfig::LIBCURL)
else()
  message(FATAL_ERROR "libcurl not found via CURL CONFIG or PkgConfig")
endif()

find_package(cnats CONFIG QUIET)
set(CMS_HAVE_NATSC 0)
if(TARGET cnats::nats_static)
  set(CMS_NATS_TARGET cnats::nats_static)
  set(CMS_HAVE_NATSC 1)
elseif(TARGET cnats::nats)
  set(CMS_NATS_TARGET cnats::nats)
  set(CMS_HAVE_NATSC 1)
elseif(PkgConfig_FOUND)
  pkg_check_modules(LIBNATS QUIET IMPORTED_TARGET libnats)
  if(TARGET PkgConfig::LIBNATS)
    set(CMS_NATS_TARGET PkgConfig::LIBNATS)
    set(CMS_HAVE_NATSC 1)
  endif()
endif()
if(CMS_HAVE_NATSC)
  message(STATUS "cms_wave1_core: using nats.c backend (${CMS_NATS_TARGET})")
else()
  message(STATUS "cms_wave1_core: nats.c not found; using OpenSSL-TLS JetStream PubAck fallback")
endif()

# The bytes of a task live in object storage and the row holds only the key (ADR 0023). One client reads
# them; the api, the seeder and the gate all call this one, and nothing else in the tree may speak S3.
if(NOT CMS_WAVE1_STANDALONE)
  find_package(AWSSDK CONFIG QUIET COMPONENTS s3)
  if(AWSSDK_FOUND)
    # The digest that makes an artefact content-addressed is a hash, and this tree already carries one hash
    # implementation: the same sodium the judge and the seeder use.
    add_library(cms_object_store STATIC src/object_store.cpp)
    add_library(cms::object_store ALIAS cms_object_store)
    target_include_directories(cms_object_store PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
    target_link_libraries(cms_object_store PUBLIC cms::core
      PRIVATE ${AWSSDK_LINK_LIBRARIES} ${CMS_SODIUM_TARGET})
    target_compile_features(cms_object_store PUBLIC cxx_std_26)
    cms_apply_warnings(cms_object_store PUBLIC)

    # The gate's handles on the client: one object in, its bytes out, and one object written with the digest it
    # was stored under — the reason on stderr otherwise.
    add_executable(cms_object_get src/object_get.cpp)
    target_link_libraries(cms_object_get PRIVATE cms::object_store)
    cms_apply_warnings(cms_object_get PRIVATE)

    add_executable(cms_object_put src/object_put.cpp)
    target_link_libraries(cms_object_put PRIVATE cms::object_store)
    cms_apply_warnings(cms_object_put PRIVATE)
  else()
    message(STATUS "AWSSDK not found; cms_object_store targets are skipped")
  endif()
endif()

# Sealing is the one part of core that needs a translation unit: libsodium's secret box, behind the deployment's key
# (ADR 0054 §4). Everything else in core is headers, so this is a target of its own rather than a member of cms::core.
add_library(cms_seal STATIC src/seal.cpp)
add_library(cms::seal ALIAS cms_seal)
target_include_directories(cms_seal PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:include>")
target_link_libraries(cms_seal PUBLIC cms::core PRIVATE ${CMS_SODIUM_TARGET})
target_compile_features(cms_seal PUBLIC cxx_std_26)
cms_apply_warnings(cms_seal PUBLIC)
cms_apply_hardening(cms_seal)
add_library(cms_code STATIC src/code_tokens.cpp src/token_similarity.cpp)
add_library(cms::code ALIAS cms_code)
target_include_directories(cms_code PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:include>")
target_link_libraries(cms_code PUBLIC cms::core)
target_compile_features(cms_code PUBLIC cxx_std_26)
cms_apply_warnings(cms_code PUBLIC)
cms_apply_hardening(cms_code)

add_library(cms_wave1_core STATIC
  src/authz/policy.cpp
  src/bus/nats_bus.cpp
  src/cache/l1_valkey.cpp
  src/crypto/envelope.cpp
  src/crypto/paseto.cpp
  src/obs/observability.cpp
  src/rpc/mtls_metadata.cpp
  src/store/garage_keys.cpp)
add_library(cms::wave1_core ALIAS cms_wave1_core)
target_include_directories(cms_wave1_core PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:include>")
target_link_libraries(cms_wave1_core
  PUBLIC cms::core ${CMS_SPDLOG_TARGET}
  PRIVATE ${CMS_SODIUM_TARGET} ${CMS_OPENSSL_SSL_TARGET} ${CMS_CURL_TARGET})
if(CMS_HAVE_NATSC)
  target_link_libraries(cms_wave1_core PRIVATE ${CMS_NATS_TARGET})
endif()
target_compile_definitions(cms_wave1_core PRIVATE CMS_HAVE_NATSC=${CMS_HAVE_NATSC})
target_compile_features(cms_wave1_core PUBLIC cxx_std_26)
cms_apply_warnings(cms_wave1_core PRIVATE)
cms_apply_hardening(cms_wave1_core)
cms_apply_sanitizers(cms_wave1_core)


target_include_directories(cms_core INTERFACE
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:include>")

target_compile_features(cms_core INTERFACE cxx_std_26)
cms_apply_warnings(cms_core INTERFACE)

# Shared East-West gRPC foundation: runtime env, mTLS credentials, PASETO assertion
# verification/minting, error mapping, channel/server bootstrap, health and reflection.
if(TARGET cms::proto)
  set(CMS_RPC_SOURCES
    src/rpc/config.cpp
    src/rpc/endpoint.cpp
    src/rpc/mtls.cpp
    src/rpc/assertion.cpp
    src/rpc/status.cpp
    src/rpc/server.cpp
    src/rpc/client.cpp)
  add_library(cms_rpc STATIC ${CMS_RPC_SOURCES})
  add_library(cms::rpc ALIAS cms_rpc)
  target_include_directories(cms_rpc PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/db/include>"
    "$<INSTALL_INTERFACE:include>")
  target_link_libraries(cms_rpc
    PUBLIC cms::proto cms::wave1_core
    PRIVATE ${CMS_SODIUM_TARGET} "${CMS_GRPC_REFLECTION_LIBRARY}")
  if(PkgConfig_FOUND)
    pkg_check_modules(CMS_RPC_LIBPQ QUIET libpq)
    if(CMS_RPC_LIBPQ_FOUND)
      target_include_directories(cms_rpc SYSTEM PUBLIC ${CMS_RPC_LIBPQ_INCLUDE_DIRS})
    endif()
  endif()
  if(NOT CMS_RPC_LIBPQ_FOUND)
    find_path(CMS_RPC_LIBPQ_INCLUDE_DIR NAMES libpq-fe.h PATH_SUFFIXES postgresql)
    if(CMS_RPC_LIBPQ_INCLUDE_DIR)
      target_include_directories(cms_rpc SYSTEM PUBLIC "${CMS_RPC_LIBPQ_INCLUDE_DIR}")
    endif()
  endif()
  target_compile_features(cms_rpc PUBLIC cxx_std_26)
  cms_apply_warnings(cms_rpc PRIVATE)
  cms_apply_hardening(cms_rpc)
  cms_apply_sanitizers(cms_rpc)
endif()

if(CMS_BUILD_TESTS)
  add_subdirectory(tests)
endif()
