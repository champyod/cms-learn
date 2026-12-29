# The generation worker: its own process, its own database role, and the deployer's model configuration. The api
# never links this, so the service cannot hold a model key even by accident (ADR 0028).
find_package(CURL REQUIRED)
find_package(OpenSSL REQUIRED)
find_package(simdjson CONFIG REQUIRED)
find_package(Drogon CONFIG REQUIRED)
include(DrogonCompat)
cms_learn_align_jsoncpp()

add_library(cms_generate_model STATIC src/artefact.cpp src/bank.cpp src/brief.cpp src/budget.cpp src/candidate.cpp
                                   src/candidates.cpp src/certify.cpp src/certify_checks.cpp src/claim.cpp
                                   src/config.cpp src/control_client.cpp src/daemon.cpp src/daemon_config.cpp src/data_frame.cpp
                                   src/grpc_clients.cpp src/grpc_mapping.cpp
                                   src/job_request.cpp src/judge.cpp src/judge_client.cpp src/limits.cpp
                                   src/model.cpp src/model_http.cpp src/oracle.cpp src/pipeline.cpp src/planner.cpp src/recorded.cpp src/sampler.cpp src/solution.cpp
                                   src/nats_wire.cpp
                                   src/process_supervisor.cpp src/quota.cpp src/seal_key.cpp src/solution_proof.cpp src/solution_sink.cpp
                                   src/queue_transport.cpp src/service.cpp
                                   src/executor.cpp src/domain_events.cpp
                                   src/sandbox.cpp
                                   src/specification.cpp
                                   src/specification_sink.cpp
                                   src/test_plan.cpp src/test_plan_score.cpp src/test_plan_sink.cpp src/statement.cpp src/statement_leak.cpp src/proof.cpp src/prover_process.cpp src/scoring.cpp
                                   src/transport.cpp src/wire.cpp)
add_library(cms::generate_model ALIAS cms_generate_model)
target_include_directories(cms_generate_model PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
if(NOT TARGET cms::rpc)
  message(FATAL_ERROR "the generator links cms::rpc; the proto/gRPC foundation is required (CMS_RPC_BUILD=ON)")
endif()
target_link_libraries(cms_generate_model PUBLIC cms::core cms::wave1_core cms::db cms::db_drogon cms::wave1_db cms::object_store cms::seal
                                     cms::rpc cms::proto
                                     CURL::libcurl simdjson::simdjson OpenSSL::SSL OpenSSL::Crypto)
find_library(CMS_GENERATE_PGCOMMON NAMES pgcommon)
find_library(CMS_GENERATE_PGPORT NAMES pgport)
if(CMS_GENERATE_PGCOMMON AND CMS_GENERATE_PGPORT)
  target_link_libraries(cms_generate_model PUBLIC "${CMS_GENERATE_PGCOMMON}" "${CMS_GENERATE_PGPORT}")
endif()
target_compile_features(cms_generate_model PUBLIC cxx_std_26)
cms_apply_warnings(cms_generate_model PUBLIC)
cms_apply_hardening(cms_generate_model)

add_executable(cms_generate src/main.cpp)
target_link_libraries(cms_generate PRIVATE cms::generate_model)
cms_apply_warnings(cms_generate PRIVATE)
cms_apply_hardening(cms_generate)

add_executable(cms_generate_daemon src/daemon_main.cpp)
target_link_libraries(cms_generate_daemon PRIVATE cms::generate_model)
cms_apply_warnings(cms_generate_daemon PRIVATE)
cms_apply_hardening(cms_generate_daemon)

if(CMS_BUILD_TESTS)
  add_subdirectory(tests)
endif()
