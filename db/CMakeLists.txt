# Wave 1 libpq foundation (connection pool, outbox store, typed service table headers) always builds
# whenever libpq is available, independent of sqlpp23/Drogon.
find_package(PostgreSQL QUIET)
if(PostgreSQL_FOUND)
  set(CMS_WAVE1_LIBPQ_TARGET PostgreSQL::PostgreSQL)
else()
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND)
    pkg_check_modules(LIBPQ QUIET IMPORTED_TARGET libpq)
    if(TARGET PkgConfig::LIBPQ)
      set(CMS_WAVE1_LIBPQ_TARGET PkgConfig::LIBPQ)
    endif()
  endif()
endif()

if(CMS_WAVE1_LIBPQ_TARGET)
  add_library(cms_wave1_db STATIC src/pg_pool.cpp src/outbox_store.cpp)
  add_library(cms::wave1_db ALIAS cms_wave1_db)

  target_include_directories(cms_wave1_db PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:include>")

  if(TARGET cms::core)
    target_link_libraries(cms_wave1_db PUBLIC cms::core ${CMS_WAVE1_LIBPQ_TARGET})
  else()
    target_include_directories(cms_wave1_db PUBLIC
      "$<BUILD_INTERFACE:${CMAKE_SOURCE_DIR}/core/include>")
    target_link_libraries(cms_wave1_db PUBLIC ${CMS_WAVE1_LIBPQ_TARGET})
  endif()

  target_compile_features(cms_wave1_db PUBLIC cxx_std_26)
  cms_apply_warnings(cms_wave1_db PRIVATE)
  cms_apply_hardening(cms_wave1_db)
  cms_apply_sanitizers(cms_wave1_db)
else()
  message(STATUS "libpq not found; cms::wave1_db is skipped (install libpq development headers)")
endif()

# A clean checkout configures without vcpkg, so an absent driver skips the sqlpp23 component rather
# than failing the build; the manifest dependency is what supplies it in every build that has one.
find_package(Sqlpp23 CONFIG QUIET)
if(Sqlpp23_FOUND)
  # The table types stay an interface target with no transport behind them, so a consumer that only
  # names a column never inherits an HTTP framework.
  add_library(cms_db INTERFACE)
  add_library(cms::db ALIAS cms_db)

  target_include_directories(cms_db INTERFACE
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:include>")

  target_link_libraries(cms_db INTERFACE sqlpp23::core)
  target_compile_features(cms_db INTERFACE cxx_std_26)
  cms_apply_warnings(cms_db INTERFACE)

  # The connector is its own target so the table types stay free of the transport: only a component
  # that reaches the server links Drogon.
  find_package(Drogon CONFIG QUIET)
  if(Drogon_FOUND)
    include(DrogonCompat)
    cms_learn_align_jsoncpp()

    add_library(cms_db_drogon STATIC src/connection.cpp src/transaction.cpp)
    add_library(cms::db_drogon ALIAS cms_db_drogon)

    target_link_libraries(cms_db_drogon PUBLIC cms::db Drogon::Drogon)
    target_compile_features(cms_db_drogon PUBLIC cxx_std_26)
    cms_apply_warnings(cms_db_drogon PRIVATE)
    cms_apply_hardening(cms_db_drogon)
    cms_apply_sanitizers(cms_db_drogon)
  else()
    message(STATUS "Drogon not found; the sqlpp23 connector is skipped (install the 'drogon' manifest dependency)")
  endif()
else()
  message(STATUS "sqlpp23 not found; the legacy sqlpp23 database layer is skipped (install the 'sqlpp23' manifest dependency)")
endif()

if(CMS_BUILD_TESTS)
  add_subdirectory(tests)
endif()
