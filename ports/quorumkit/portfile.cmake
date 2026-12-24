# The C ABI loads the Lean runtime. The C++ driver is a static archive.
vcpkg_check_linkage(ONLY_DYNAMIC_LIBRARY)

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO bringhurst/quorumkit
    REF 20d12751f91663f2df78454a76d17e3687576b56
    SHA512 49b31f9d6bcace819172a4781117baf62e81a44c34bf22456665a315f904e7a2595d37feacb8ce918bfde9ae5d8d46eede53632ccc9865fbb1960f2beba371c7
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
