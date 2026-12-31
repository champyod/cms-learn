# Drogon's exported interface names jsoncpp by a target the system jsoncpp package does not define,
# so any target linking Drogon has to align the two names first.
function(cms_learn_align_jsoncpp)
  find_package(jsoncpp CONFIG QUIET)
  if(NOT TARGET jsoncpp_lib)
    if(TARGET jsoncpp_static)
      add_library(jsoncpp_lib ALIAS jsoncpp_static)
    elseif(TARGET JsonCpp::JsonCpp)
      add_library(jsoncpp_lib INTERFACE IMPORTED)
      set_target_properties(jsoncpp_lib PROPERTIES
        INTERFACE_LINK_LIBRARIES JsonCpp::JsonCpp)
    else()
      find_path(CMS_JSONCPP_INCLUDE_DIR NAMES json/json.h PATH_SUFFIXES jsoncpp)
      find_library(CMS_JSONCPP_LIBRARY NAMES jsoncpp)
      if(CMS_JSONCPP_INCLUDE_DIR AND CMS_JSONCPP_LIBRARY)
        add_library(jsoncpp_lib INTERFACE IMPORTED)
        set_target_properties(jsoncpp_lib PROPERTIES
          INTERFACE_INCLUDE_DIRECTORIES "${CMS_JSONCPP_INCLUDE_DIR}"
          INTERFACE_LINK_LIBRARIES "${CMS_JSONCPP_LIBRARY}")
      endif()
    endif()
  endif()
endfunction()
