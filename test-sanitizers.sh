#!/bin/bash
# Check native calls and braft simulations for memory and arithmetic errors.

set -euo pipefail

cd "$(dirname "$0")"
readonly OUT="${1:-.lake/build/sanitizers}"
readonly SANITIZERS='-fsanitize=address,undefined'
readonly FLAGS="${SANITIZERS} -fno-omit-frame-pointer -fno-sanitize-recover=all"

export CC="${CC:-clang}" CXX="${CXX:-clang++}"
export CFLAGS="${CFLAGS:-} ${FLAGS}" CXXFLAGS="${CXXFLAGS:-} ${FLAGS}"
export LDFLAGS="${LDFLAGS:-} ${SANITIZERS}"

# Lean manages its own alternate signal stack.
export ASAN_OPTIONS="use_sigaltstack=0${ASAN_OPTIONS:+:${ASAN_OPTIONS}}"
readonly LEAKS="suppressions=${PWD}/tests/lsan.supp"
export LSAN_OPTIONS="${LEAKS}${LSAN_OPTIONS:+:${LSAN_OPTIONS}}"

cmake -S tests -B "${OUT}/native" -DCMAKE_BUILD_TYPE=Debug \
  -DQUORUMKIT_BUILD_BPCON="${QUORUMKIT_BUILD_BPCON:-OFF}" \
  -DQUORUMKIT_BUILD_SWIM="${QUORUMKIT_BUILD_SWIM:-OFF}"
cmake --build "${OUT}/native" --parallel 4
ctest --test-dir "${OUT}/native" --output-on-failure --no-tests=error

cmake -S . -B "${OUT}/adapter" -DCMAKE_BUILD_TYPE=Debug \
  -DQUORUMKIT_BUILD_BRAFT_COMPAT=ON -DQUORUMKIT_INSTALL=OFF
cmake --build "${OUT}/adapter" --parallel 4
ctest --test-dir "${OUT}/adapter" --output-on-failure --no-tests=error \
  -L '^simulation$'
