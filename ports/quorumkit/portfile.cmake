# The C ABI loads the Lean runtime. Each C++ driver ships as a static archive.
vcpkg_check_linkage(ONLY_DYNAMIC_LIBRARY)

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO bringhurst/quorumkit
    REF bbfb78f58ad916f5002f2349c0ecc5fae7697415
    SHA512 5f82504a1a3c1dbcbd4f948e79a9a66fedcb6a32c5f8b29bdb7a6372260ba7d5731c53e87a87fa4b39fc6cb81a1733a705a90770210e9417eabe8151cd3ac8bf
)

vcpkg_check_features(OUT_FEATURE_OPTIONS feature_options
    FEATURES
        backup      QUORUMKIT_BUILD_BACKUP
        braft       QUORUMKIT_BUILD_BRAFT_COMPAT
        braft-node  QUORUMKIT_BUILD_BRAFT_CPP_SHIM
        brpc        QUORUMKIT_BUILD_BRPC
        merged-meta QUORUMKIT_BUILD_BRAFT_MERGED_META
)

if("backup" IN_LIST FEATURES)
    # A native voter can export a local image without the braft adapter.
    list(APPEND feature_options -DQUORUMKIT_BUILD_RAFT_PEER=ON)
endif()

if("braft-node" IN_LIST FEATURES)
    # Use the same headers as the stock interop job. The shim implements
    # Node, so the application needs no stock braft library.
    vcpkg_from_github(
        OUT_SOURCE_PATH BRAFT_SOURCE
        REPO baidu/braft
        REF 8d0128e02a2959f9cc427d5f97ed730ee6a6b410
        SHA512 f28afbf5fe8a354872c252580e2d679f7a66944a554f0c8e9331b8a68b6a87659d59fbbc41c3ada55e09a265032290bcef567c99a7428604d08f7885f97cf6d7
    )
    list(APPEND feature_options
        -DQUORUMKIT_BUNDLE_BRAFT_HEADERS=ON
        "-DQUORUMKIT_BRAFT_PROTO_DIR=${BRAFT_SOURCE}/src"
    )
endif()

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
if("braft-node" IN_LIST FEATURES)
    file(INSTALL "${licenses}/braft" DESTINATION "${CURRENT_PACKAGES_DIR}/share/${PORT}")
    set(braft_license "${licenses}/braft/LICENSE")
endif()

vcpkg_install_copyright(FILE_LIST
    ${braft_license}
    "${licenses}/LICENSE"
    "${licenses}/Lean/LICENSE"
    "${licenses}/Lean/LICENSES"
)
# Both configurations use the release tool and its sibling libraries.
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/tools"
                    "${CURRENT_PACKAGES_DIR}/share/licenses"
                    "${CURRENT_PACKAGES_DIR}/debug/share"
                    "${CURRENT_PACKAGES_DIR}/debug/include")
