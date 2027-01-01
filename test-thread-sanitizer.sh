#!/bin/bash
# Look for data races in the C and C++ tests with ThreadSanitizer.

set -euo pipefail

cd "$(dirname "$0")"
readonly OUT="${1:-.lake/build/thread-sanitizer}"
readonly FLAGS='-fsanitize=thread -fno-omit-frame-pointer'

export CC="${CC:-clang}" CXX="${CXX:-clang++}"
export CFLAGS="${CFLAGS:-} ${FLAGS}" CXXFLAGS="${CXXFLAGS:-} ${FLAGS}"
export LDFLAGS="${LDFLAGS:-} -fsanitize=thread"

cmake -S tests -B "${OUT}" -DCMAKE_BUILD_TYPE=Debug \
  -DQUORUMKIT_BUILD_BPCON="${QUORUMKIT_BUILD_BPCON:-OFF}" \
  -DQUORUMKIT_BUILD_SWIM="${QUORUMKIT_BUILD_SWIM:-OFF}"
cmake --build "${OUT}" --parallel 4
ctest --test-dir "${OUT}" --output-on-failure --no-tests=error

# Race cancellation against application and contend for the last
# snapshot reservation. These clients need the live peer and protobuf.
cmake -S . -B "${OUT}/peer" -DCMAKE_BUILD_TYPE=Debug \
  -DQUORUMKIT_BUILD_RAFT_PEER=ON -DQUORUMKIT_INSTALL=OFF
cmake --build "${OUT}/peer" --parallel 4 --target \
  raft_writes raft_peer_c raft_peer_cpp raft_capture_pool raft_capture_lease raft_capture_c raft_offer_pool
ctest --test-dir "${OUT}/peer" --output-on-failure --no-tests=error \
  -R '^raft_(writes|peer_c|peer_cpp|capture_pool|capture_lease|capture_c|offer_pool)$'
