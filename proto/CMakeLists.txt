# Wire contract: generate C++ and gRPC stubs for proto/cms/v1/*.proto into the build tree.
# Generated sources are output-only and compiled without the project warning set.
find_package(PkgConfig REQUIRED)
pkg_check_modules(CMS_GRPCXX REQUIRED IMPORTED_TARGET grpc++)
pkg_check_modules(CMS_PROTOBUF REQUIRED IMPORTED_TARGET protobuf)
find_program(CMS_PROTOC_EXECUTABLE NAMES protoc REQUIRED)
find_program(CMS_GRPC_CPP_PLUGIN NAMES grpc_cpp_plugin REQUIRED)
find_library(CMS_GRPC_REFLECTION_LIBRARY NAMES grpc++_reflection REQUIRED)
set(CMS_GRPC_REFLECTION_LIBRARY "${CMS_GRPC_REFLECTION_LIBRARY}" CACHE INTERNAL "gRPC reflection library")

set(CMS_PROTO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}")
set(CMS_PROTO_GEN_DIR "${CMAKE_CURRENT_BINARY_DIR}/generated")

set(CMS_PROTO_CPP_OUT "--cpp_out=generated")
set(CMS_PROTO_GRPC_OUT "--grpc_out=generated")
set(CMS_PROTO_PLUGIN "--plugin=protoc-gen-grpc=${CMS_GRPC_CPP_PLUGIN}")

set(CMS_PROTO_NAMES
  admin_uds
  auth
  bank
  classroom
  common
  control
  generator
  judge
  submission)

set(CMS_PROTO_FILES)
set(CMS_PROTO_GEN_FILES)
foreach(name IN LISTS CMS_PROTO_NAMES)
  list(APPEND CMS_PROTO_FILES "${CMS_PROTO_ROOT}/cms/v1/${name}.proto")
  list(APPEND CMS_PROTO_GEN_FILES
    "${CMS_PROTO_GEN_DIR}/cms/v1/${name}.pb.cc"
    "${CMS_PROTO_GEN_DIR}/cms/v1/${name}.pb.h"
    "${CMS_PROTO_GEN_DIR}/cms/v1/${name}.grpc.pb.cc"
    "${CMS_PROTO_GEN_DIR}/cms/v1/${name}.grpc.pb.h")
endforeach()

add_custom_command(
  OUTPUT ${CMS_PROTO_GEN_FILES}
  COMMAND ${CMAKE_COMMAND} -E make_directory "${CMS_PROTO_GEN_DIR}"
  COMMAND ${CMS_PROTOC_EXECUTABLE}
    -I "${CMS_PROTO_ROOT}"
    "${CMS_PROTO_CPP_OUT}"
    "${CMS_PROTO_GRPC_OUT}"
    "${CMS_PROTO_PLUGIN}"
    ${CMS_PROTO_FILES}
  DEPENDS ${CMS_PROTO_FILES}
  WORKING_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}"
  VERBATIM)
set_source_files_properties(${CMS_PROTO_GEN_FILES} PROPERTIES GENERATED TRUE SKIP_AUTOGEN TRUE)

add_library(cms_proto STATIC ${CMS_PROTO_GEN_FILES})
add_library(cms::proto ALIAS cms_proto)
target_include_directories(cms_proto SYSTEM PUBLIC
  "$<BUILD_INTERFACE:${CMS_PROTO_GEN_DIR}>"
  "$<INSTALL_INTERFACE:include>")
target_link_libraries(cms_proto PUBLIC PkgConfig::CMS_GRPCXX PkgConfig::CMS_PROTOBUF)
target_compile_features(cms_proto PUBLIC cxx_std_26)
target_compile_options(cms_proto PRIVATE -w)
set_target_properties(cms_proto PROPERTIES POSITION_INDEPENDENT_CODE ON)
