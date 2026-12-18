# Overlay of the registry port, pinned to the upstream release instead of the registry version.
#
# The registry still ships 1.9.13, which predates the fix for requests carrying both Content-Length
# and Transfer-Encoding, a request-smuggling primitive, and the NUL-path rejection in static routing.
# Two registry patches are absent here. 0004 rewrites drogon_ctl view generation and does not apply
# to this release; this project renders with Inja and never enables the ctl feature. 0005 backports a
# chunked-encoding fix into 1.9.13 that this release already contains.
#
# 0004-db-client-teardown.patch is ours, not a registry patch: the last DbClient shared_ptr can be
# released inside a DbLoop callback, and destroying the loop pool on that thread made
# EventLoopThread::~EventLoopThread join itself (std::system_error: Resource deadlock avoided) and
# abort the process (upstream drogon issue #2552, open; upstream PR #2556 takes the same shape). It
# holds the pool in a unique_ptr and defers its teardown to a helper thread when the destructor runs
# on a loop thread; drop the patch when a drogon release carries the fix.
vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO drogonframework/drogon
    REF "v${VERSION}"
    SHA512 19108dc00cfe0ca46eb45e1c47808ba742f41626407ced322202c417a1ce159e787fbe54c435c6543790df6ee97447875555d4a81cfcfd55bb82a2778e57cf4b
    HEAD_REF master
    PATCHES
        0001-vcpkg.patch
        0002-drogon-config.patch
        0003-deps-redis.patch
        0004-db-client-teardown.patch
)

vcpkg_check_features(
    OUT_FEATURE_OPTIONS FEATURE_OPTIONS
    FEATURES
        ctl      BUILD_CTL
        mysql    BUILD_MYSQL
        orm      BUILD_ORM
        postgres BUILD_POSTGRESQL
        postgres LIBPQ_BATCH_MODE
        redis    BUILD_REDIS
        sqlite3  BUILD_SQLITE
        yaml     BUILD_YAML_CONFIG
)

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    DISABLE_PARALLEL_CONFIGURE
    OPTIONS
        -DBUILD_EXAMPLES=OFF
        -DUSE_SUBMODULE=OFF
        ${FEATURE_OPTIONS}
)

vcpkg_cmake_install(ADD_BIN_TO_PATH)

vcpkg_cmake_config_fixup(CONFIG_PATH lib/cmake/Drogon)

vcpkg_fixup_pkgconfig()

if("ctl" IN_LIST FEATURES)
    set(ctl_tool_names _drogon_ctl drogon_ctl)
    if(NOT VCPKG_TARGET_IS_WINDOWS)
        list(APPEND ctl_tool_names dg_ctl)
    endif()
    vcpkg_copy_tools(TOOL_NAMES ${ctl_tool_names} AUTO_CLEAN)
endif()

file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include")
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/share")

file(INSTALL "${CMAKE_CURRENT_LIST_DIR}/usage" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
vcpkg_install_copyright(FILE_LIST
    "${SOURCE_PATH}/LICENSE"
    "${SOURCE_PATH}/orm_lib/COPYING"
)

vcpkg_copy_pdbs()
