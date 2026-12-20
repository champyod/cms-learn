# The core owns policy types and one client that speaks to the object store. Everything else stays out:
# no HTTP framework, no database driver, no logging backend, so a component that only wants the error and
# capability vocabulary links the header-only library and nothing else.
add_library(cms_core INTERFACE)
add_library(cms::core ALIAS cms_core)

# The bytes of a task live in object storage and the row holds only the key (ADR 0023). One client reads
# them; the api, the seeder and the gate all call this one, and nothing else in the tree may speak S3.
find_package(AWSSDK CONFIG REQUIRED COMPONENTS s3)
# The digest that makes an artefact content-addressed is a hash, and this tree already carries one hash
# implementation: the same sodium the judge and the seeder use.
find_package(unofficial-sodium CONFIG REQUIRED)
add_library(cms_object_store STATIC src/object_store.cpp)
add_library(cms::object_store ALIAS cms_object_store)
target_include_directories(cms_object_store PUBLIC "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>")
target_link_libraries(cms_object_store PUBLIC cms::core
  PRIVATE ${AWSSDK_LINK_LIBRARIES} unofficial-sodium::sodium)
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

# Sealing is the one part of core that needs a translation unit: libsodium's secret box, behind the deployment's key
# (ADR 0054 §4). Everything else in core is headers, so this is a target of its own rather than a member of cms::core.
add_library(cms_seal STATIC src/seal.cpp)
add_library(cms::seal ALIAS cms_seal)
target_include_directories(cms_seal PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:include>")
target_link_libraries(cms_seal PUBLIC cms::core PRIVATE unofficial-sodium::sodium)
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


target_include_directories(cms_core INTERFACE
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:include>")

target_compile_features(cms_core INTERFACE cxx_std_26)
cms_apply_warnings(cms_core INTERFACE)

if(CMS_BUILD_TESTS)
  add_subdirectory(tests)
endif()
