cmake_minimum_required(VERSION 3.28)
project(cms_learn LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(ProjectSettings)
include(Sanitizers)
include(CmsGrpc)

# The runtime stage's libstdc++6 is GCC 14's, so a dynamically linked GCC-16 binary would fail on GLIBCXX versions.
if(NOT CMS_LEARN_SANITIZE)
  add_link_options(-static-libstdc++ -static-libgcc)
endif()

enable_testing()

option(CMS_BUILD_TESTS "Build the C++ test binaries" ON)
set(CMS_RPC_BUILD "AUTO" CACHE STRING
  "Build proto + cms::rpc targets: AUTO (when gRPC/protobuf tools are found), ON (require), OFF (skip)")

cms_resolve_rpc_build(CMS_RPC_BUILD_ENABLED)
if(CMS_RPC_BUILD_ENABLED)
  add_subdirectory(proto)
endif()

add_subdirectory(core)
add_subdirectory(generator)
add_subdirectory(db)
add_subdirectory(services/control)
add_subdirectory(services/auth)
add_subdirectory(cmsctl)
add_subdirectory(services/bank)
add_subdirectory(services/classroom)
add_subdirectory(services/submission)
add_subdirectory(services/judge)
add_subdirectory(services/gateway)
add_subdirectory(services/api)
add_subdirectory(references)
