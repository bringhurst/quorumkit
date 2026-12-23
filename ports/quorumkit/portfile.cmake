# The C ABI loads the Lean runtime. The C++ driver is a static archive.
vcpkg_check_linkage(ONLY_DYNAMIC_LIBRARY)

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO bringhurst/quorumkit
    REF c666049a3283e448d493d799434d301ba2d8f41e
    SHA512 b8008c9e64a2ef7b8bc4e9aeac0a03ef0832cb8b24b314b4cc988878c65bb5db0f8eacdefa41b87f0f914f7248d512f13417a726c0b3877c6d4faa6f78d6a3ad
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
