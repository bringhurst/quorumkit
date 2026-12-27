# The C ABI loads the Lean runtime. Each C++ driver ships as a static archive.
vcpkg_check_linkage(ONLY_DYNAMIC_LIBRARY)

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO bringhurst/quorumkit
    REF db2d7b77cab21873c0a54e82a9ee791a4b0a1f34
    SHA512 2292ed0683e261e05c753fc2cc4fe97f8a5ba4db9e58c4d98c4a97c7af989ff03dc24668fc9b31ea70ff5bfaf407b4ba4e7ad59e5f3f8dc7bcefc62e5ab7f653
)

vcpkg_check_features(OUT_FEATURE_OPTIONS feature_options
    FEATURES
        braft       QUORUMKIT_BUILD_BRAFT_COMPAT
        merged-meta QUORUMKIT_BUILD_BRAFT_MERGED_META
)

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DBUILD_TESTING=OFF
        -DQUORUMKIT_INSTALL=ON
        ${feature_options}
)
vcpkg_cmake_install()
vcpkg_cmake_config_fixup(CONFIG_PATH lib/cmake/QuorumKit)
file(INSTALL "${CURRENT_PORT_DIR}/usage" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")

set(licenses "${CURRENT_PACKAGES_DIR}/share/licenses/QuorumKit")
vcpkg_install_copyright(FILE_LIST
    "${licenses}/LICENSE"
    "${licenses}/Lean/LICENSE"
    "${licenses}/Lean/LICENSES"
)
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/share/licenses"
                    "${CURRENT_PACKAGES_DIR}/debug/share"
                    "${CURRENT_PACKAGES_DIR}/debug/include")
