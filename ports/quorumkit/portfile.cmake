# The C ABI loads the Lean runtime. Each C++ driver ships as a static archive.
vcpkg_check_linkage(ONLY_DYNAMIC_LIBRARY)

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO bringhurst/quorumkit
    REF 17f984e5bbd9106cb4329071d1aff2e88595a76b
    SHA512 f19361f17625afe44707267b9c5412a6cf97544220ca66a286abc3d7c1e95f3a37b1f8d198d8e07bcff5971c097ea297eae34869ea9572d69e742d854f9b8110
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
