add_library(cmsctl_lib STATIC
  src/admin_client.cpp
  src/cli.cpp
  src/uds_client.cpp)
add_library(cms::ctl_lib ALIAS cmsctl_lib)

target_include_directories(cmsctl_lib PUBLIC
  "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
  "$<INSTALL_INTERFACE:include>")

target_link_libraries(cmsctl_lib PUBLIC cms::wave1_core)
if(TARGET cms::rpc)
  target_link_libraries(cmsctl_lib PUBLIC cms::rpc)
endif()
target_compile_features(cmsctl_lib PUBLIC cxx_std_26)
cms_apply_warnings(cmsctl_lib PRIVATE)
cms_apply_hardening(cmsctl_lib)
cms_apply_sanitizers(cmsctl_lib)

add_executable(cmsctl src/main.cpp)
target_link_libraries(cmsctl PRIVATE cms::ctl_lib)
target_compile_features(cmsctl PRIVATE cxx_std_26)
cms_apply_warnings(cmsctl PRIVATE)
cms_apply_hardening(cmsctl)
cms_apply_sanitizers(cmsctl)

if(CMS_BUILD_TESTS)
  add_executable(cmsctl_tests tests/cmsctl_test.cpp)
  target_link_libraries(cmsctl_tests PRIVATE cms::ctl_lib)
  target_compile_features(cmsctl_tests PRIVATE cxx_std_26)
  cms_apply_warnings(cmsctl_tests PRIVATE)
  cms_apply_hardening(cmsctl_tests)
  cms_apply_sanitizers(cmsctl_tests)
  add_test(NAME cmsctl_tests COMMAND cmsctl_tests)
  if(DEFINED CMS_LEARN_TEST_ENVIRONMENT)
    set_tests_properties(cmsctl_tests PROPERTIES ENVIRONMENT "${CMS_LEARN_TEST_ENVIRONMENT}")
  endif()
endif()
