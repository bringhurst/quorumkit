#!/bin/sh
set -eu

cd "$(dirname "$0")"
lake build QuorumKit QuorumKit.ElectionHistory
lake env env LEAN_NUM_THREADS=0 leanchecker -v QuorumKit
lake env env LEAN_NUM_THREADS=0 leanchecker -v QuorumKit.ElectionHistory
lake env lean tests/axiom_audit.lean
lake env lean -DwarningAsError=true tests/election_history.lean
lake env lean -DwarningAsError=true examples/recipes/Revision.lean

out=.lake/build/smoke-cmake
cmake -S tests -B "$out"
cmake --build "$out" --parallel
ctest --test-dir "$out" --output-on-failure
