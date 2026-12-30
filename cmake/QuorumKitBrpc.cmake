# A static brpc archive needs its full link list, including the Debug
# variants of protobuf and LevelDB. Use the package target when available.
if(TARGET QuorumKit::BraftBrpc)
  return()
endif()

if(NOT TARGET brpc::brpc AND NOT TARGET unofficial::brpc::brpc)
  find_package(unofficial-brpc CONFIG QUIET)
endif()

if(TARGET brpc::brpc)
  set(_quorumkit_brpc brpc::brpc)
elseif(TARGET unofficial::brpc::brpc)
  set(_quorumkit_brpc unofficial::brpc::brpc)
else()
  # A stock brpc install publishes brpc.pc.
  find_package(PkgConfig QUIET)
  if(PkgConfig_FOUND AND NOT TARGET PkgConfig::QUORUMKIT_BRPC)
    pkg_check_modules(QUORUMKIT_BRPC QUIET IMPORTED_TARGET brpc)
  endif()
  set(_quorumkit_brpc PkgConfig::QUORUMKIT_BRPC)
endif()

if(TARGET ${_quorumkit_brpc})
  add_library(QuorumKit::BraftBrpc INTERFACE IMPORTED)
  target_link_libraries(QuorumKit::BraftBrpc INTERFACE ${_quorumkit_brpc})
endif()
unset(_quorumkit_brpc)
