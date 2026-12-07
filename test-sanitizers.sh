#!/bin/sh
set -eu

cd "$(dirname "$0")"
out=${1:-.lake/build/sanitizers}
flags='-fsanitize=address,undefined -fno-omit-frame-pointer -fno-sanitize-recover=all'
export CC="${CC:-clang}" CXX="${CXX:-clang++}"
export CFLAGS="${CFLAGS:-} $flags" CXXFLAGS="${CXXFLAGS:-} $flags"
export LDFLAGS="${LDFLAGS:-} -fsanitize=address,undefined"

# Lean manages its own alternate signal stack.
export ASAN_OPTIONS="use_sigaltstack=0${ASAN_OPTIONS:+:$ASAN_OPTIONS}"
export LSAN_OPTIONS="suppressions=$PWD/tests/lsan.supp${LSAN_OPTIONS:+:$LSAN_OPTIONS}"

cmake -S tests -B "$out/native" -DCMAKE_BUILD_TYPE=Debug
cmake --build "$out/native" --parallel 4
ctest --test-dir "$out/native" --output-on-failure --no-tests=error

cmake -S . -B "$out/adapter" -DCMAKE_BUILD_TYPE=Debug \
  -DQUORUMKIT_BUILD_BRAFT_COMPAT=ON -DQUORUMKIT_INSTALL=OFF
cmake --build "$out/adapter" --parallel 4
ctest --test-dir "$out/adapter" --output-on-failure --no-tests=error -L '^simulation$'
