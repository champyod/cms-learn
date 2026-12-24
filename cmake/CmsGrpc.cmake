# Build contract for the Wave 7 proto + East-West gRPC foundation.
#
# CMS_RPC_BUILD selects whether proto/ and cms::rpc are part of the build:
#   AUTO (default) - build when pkg-config grpc++/protobuf, protoc, grpc_cpp_plugin and
#                    grpc++_reflection are all present; otherwise skip with a status line.
#   ON             - require the dependencies and fail loudly naming what is missing.
#   OFF            - skip proto/ and cms::rpc; service executables that link them are skipped.
#
# CI installs the Debian toolchain (libgrpc++-dev protobuf-compiler protobuf-compiler-grpc
# libprotobuf-dev pkg-config) and leaves CMS_RPC_BUILD at AUTO.

find_package(PkgConfig QUIET)
set(CMS_RPC_MISSING "")
if(PkgConfig_FOUND)
  pkg_check_modules(CMS_GRPCXX QUIET grpc++)
  pkg_check_modules(CMS_PROTOBUF QUIET protobuf)
  if(NOT CMS_GRPCXX_FOUND)
    list(APPEND CMS_RPC_MISSING "pkg-config grpc++")
  endif()
  if(NOT CMS_PROTOBUF_FOUND)
    list(APPEND CMS_RPC_MISSING "pkg-config protobuf")
  endif()
else()
  list(APPEND CMS_RPC_MISSING "pkg-config")
endif()
find_program(CMS_PROTOC_EXECUTABLE NAMES protoc)
if(NOT CMS_PROTOC_EXECUTABLE)
  list(APPEND CMS_RPC_MISSING "protoc")
endif()
find_program(CMS_GRPC_CPP_PLUGIN NAMES grpc_cpp_plugin)
if(NOT CMS_GRPC_CPP_PLUGIN)
  list(APPEND CMS_RPC_MISSING "grpc_cpp_plugin")
endif()
find_library(CMS_GRPC_REFLECTION_LIBRARY NAMES grpc++_reflection)
if(NOT CMS_GRPC_REFLECTION_LIBRARY)
  list(APPEND CMS_RPC_MISSING "grpc++_reflection")
endif()

if(CMS_RPC_MISSING)
  set(CMS_RPC_DEPS_FOUND FALSE)
else()
  set(CMS_RPC_DEPS_FOUND TRUE)
endif()

function(cms_resolve_rpc_build out_var)
  set(_mode "${CMS_RPC_BUILD}")
  if(_mode STREQUAL "")
    set(_mode AUTO)
  endif()
  string(TOUPPER "${_mode}" _upper)
  if(_upper STREQUAL "OFF")
    set(${out_var} FALSE PARENT_SCOPE)
    message(STATUS "cms_rpc: skipped (CMS_RPC_BUILD=OFF)")
    return()
  endif()
  list(JOIN CMS_RPC_MISSING ", " _missing)
  if(_upper STREQUAL "ON")
    if(NOT CMS_RPC_DEPS_FOUND)
      message(FATAL_ERROR
        "CMS_RPC_BUILD=ON but gRPC/protobuf build dependencies are missing: ${_missing}. "
        "Install libgrpc++-dev protobuf-compiler protobuf-compiler-grpc libprotobuf-dev pkg-config "
        "or set CMS_RPC_BUILD=OFF.")
    endif()
    set(${out_var} TRUE PARENT_SCOPE)
    message(STATUS "cms_rpc: enabled (CMS_RPC_BUILD=ON)")
    return()
  endif()
  if(_upper STREQUAL "AUTO")
    if(CMS_RPC_DEPS_FOUND)
      set(${out_var} TRUE PARENT_SCOPE)
      message(STATUS "cms_rpc: enabled (gRPC/protobuf toolchain found)")
    else()
      set(${out_var} FALSE PARENT_SCOPE)
      message(STATUS
        "cms_rpc: skipped (missing: ${_missing}); install the gRPC/protobuf toolchain or set CMS_RPC_BUILD=ON to require it")
    endif()
    return()
  endif()
  message(FATAL_ERROR "CMS_RPC_BUILD must be AUTO, ON or OFF (got '${CMS_RPC_BUILD}')")
endfunction()
