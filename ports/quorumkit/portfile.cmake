# The C ABI loads the Lean runtime. Each C++ driver ships as a static archive.
vcpkg_check_linkage(ONLY_DYNAMIC_LIBRARY)

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO bringhurst/quorumkit
    REF 241732e4557911493562439bb08a4814d12c6520
    SHA512 e5c1d55dfe4964590f21ce5b235c9c9f95da6ea7c6dcd1abac196335d2d8a60294d19cbb62ca3fbceb26bf29bae24d0a39e354bdc9446669f7c08f1c5f570cf6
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
    # Set the final directory after vcpkg sets bin, so the checker can
    # find the SDK libraries relative to its own location.
    OPTIONS_RELEASE -DCMAKE_INSTALL_BINDIR:STRING=tools/${PORT}
    OPTIONS_DEBUG -DCMAKE_INSTALL_BINDIR:STRING=tools/${PORT}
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
# Both configurations use the release tool and its sibling libraries.
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/tools"
                    "${CURRENT_PACKAGES_DIR}/share/licenses"
                    "${CURRENT_PACKAGES_DIR}/debug/share"
                    "${CURRENT_PACKAGES_DIR}/debug/include")
