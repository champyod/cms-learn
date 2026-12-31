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

# The table types stay an interface target with no transport behind them, so a consumer that only
# names a column never inherits an HTTP framework.
find_package(Sqlpp23 CONFIG REQUIRED)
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
find_package(Drogon CONFIG REQUIRED)
include(DrogonCompat)
cms_learn_align_jsoncpp()

add_library(cms_db_drogon STATIC src/connection.cpp src/transaction.cpp)
add_library(cms::db_drogon ALIAS cms_db_drogon)

target_link_libraries(cms_db_drogon PUBLIC cms::db Drogon::Drogon)
target_compile_features(cms_db_drogon PUBLIC cxx_std_26)
cms_apply_warnings(cms_db_drogon PRIVATE)
cms_apply_hardening(cms_db_drogon)
cms_apply_sanitizers(cms_db_drogon)

if(CMS_BUILD_TESTS)
  add_subdirectory(tests)
endif()
