#!/bin/sh
set -eu

cd "$(dirname "$0")"

lake build QuorumKit QuorumKit.Raft.History

# leanchecker visits every built module under this prefix.
lake env env LEAN_NUM_THREADS=0 leanchecker -v QuorumKit
lake env lean -DwarningAsError=true tests/lean/axiom_audit.lean

lake build HistoryTests
lake env lean -DwarningAsError=true tests/lean/client_history.lean
lake env lean -DwarningAsError=true examples/raft/FirstVote.lean
lake env lean -DwarningAsError=true examples/recipes/Revision.lean

out=.lake/build/smoke-cmake
cmake -S tests -B "$out"
cmake --build "$out" --parallel
ctest --test-dir "$out" --output-on-failure
