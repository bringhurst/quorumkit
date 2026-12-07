#!/bin/sh
set -eu

cd "$(dirname "$0")"
lake build
lake env leanchecker QuorumKit
lake env lean tests/axiom_audit.lean

out=.lake/build/smoke-cmake
cmake -S tests -B "$out"
cmake --build "$out" --parallel
ctest --test-dir "$out" --output-on-failure
