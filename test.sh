#!/bin/bash
# Check the Lean proofs and examples, then exercise the native APIs.

set -euo pipefail

cd "$(dirname "$0")"

lake build QuorumKit QuorumKit.ABD.History QuorumKit.Paxos.History \
  QuorumKit.Paxos.History.Fast.Native QuorumKit.Paxos.History.Fast.Reachable \
  QuorumKit.Paxos.History.Ring QuorumKit.BPCon.History.Save \
  QuorumKit.Raft.History QuorumKit.Foundation.Overlap

# leanchecker visits every built module under this prefix.
lake env env LEAN_NUM_THREADS=0 leanchecker -v QuorumKit
lake env lean -DwarningAsError=true tests/lean/axiom_audit.lean

lake build HistoryTests
lake env lean -DwarningAsError=true tests/lean/client_history.lean
lake env lean -DwarningAsError=true examples/abd/Sign.lean
lake env lean -DwarningAsError=true --run examples/bpcon/Witness.lean
lake env lean -DwarningAsError=true examples/paxos/Drawing.lean
lake env lean -DwarningAsError=true --run examples/paxos/Grid.lean
lake env lean -DwarningAsError=true --run examples/paxos/Fast.lean
lake env lean -DwarningAsError=true examples/raft/FirstVote.lean
lake env lean -DwarningAsError=true examples/recipes/Revision.lean

readonly OUT=.lake/build/smoke-cmake
cmake -S tests -B "${OUT}" -DQUORUMKIT_BUILD_BPCON="${QUORUMKIT_BUILD_BPCON:-OFF}"
cmake --build "${OUT}" --parallel
ctest --test-dir "${OUT}" --output-on-failure
