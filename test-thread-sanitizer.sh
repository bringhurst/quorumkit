#!/bin/sh
set -eu

cd "$(dirname "$0")"
out=${1:-.lake/build/thread-sanitizer}
flags='-fsanitize=thread -fno-omit-frame-pointer'
export CC="${CC:-clang}" CXX="${CXX:-clang++}"
export CFLAGS="${CFLAGS:-} $flags" CXXFLAGS="${CXXFLAGS:-} $flags"
export LDFLAGS="${LDFLAGS:-} -fsanitize=thread"

cmake -S tests -B "$out" -DCMAKE_BUILD_TYPE=Debug
cmake --build "$out" --parallel 4
ctest --test-dir "$out" --output-on-failure --no-tests=error
