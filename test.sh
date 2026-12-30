#!/bin/bash
# Check the Lean proofs and examples, then exercise the native APIs.

set -euo pipefail

cd "$(dirname "$0")"

lake build QuorumKit QuorumKit.ABD.History QuorumKit.Paxos.History \
  QuorumKit.Paxos.History.Fast.Native QuorumKit.Paxos.History.Fast.Reachable \
  QuorumKit.Paxos.History.Ring QuorumKit.BPCon.History.Save \
  QuorumKit.Raft.History QuorumKit.SWIM.History SwimDesk QuorumKit.Zab.History \
  QuorumKit.HistoryChecks.Proofs \
  QuorumKit.Foundation.Overlap QuorumKit.Specification.Storage \
  QuorumKit.AtomicCommit.History QuorumKit.Placement.History \
  QuorumKit.SegmentedLog.History QuorumKit.Sharding.History

# leanchecker visits every built module under this prefix.
lake env env LEAN_NUM_THREADS=0 leanchecker -v QuorumKit
lake env lean -DwarningAsError=true tests/lean/axiom_audit.lean

lake build HistoryTests
lake env lean -DwarningAsError=true tests/lean/client_history.lean

lake env lean -DwarningAsError=true lean/examples/raft/FirstVote.lean
lake env lean -DwarningAsError=true lean/examples/abd/Sign.lean
lake env lean -DwarningAsError=true --run lean/examples/atomic-commit/Decision.lean
lake env lean -DwarningAsError=true --run lean/examples/bpcon/Witness.lean
lake env lean -DwarningAsError=true lean/examples/paxos/Drawing.lean
lake env lean -DwarningAsError=true --run lean/examples/paxos/Grid.lean
lake env lean -DwarningAsError=true --run lean/examples/paxos/Fast.lean
lake env lean -DwarningAsError=true --run lean/examples/placement/Stores.lean
lake env lean -DwarningAsError=true --run lean/examples/segmented-log/Archive.lean
lake env lean -DwarningAsError=true --run lean/examples/segmented-log/Election.lean
lake env lean -DwarningAsError=true --run lean/examples/segmented-log/LostReply.lean
lake env lean -DwarningAsError=true --run lean/examples/segmented-log/Seal.lean
lake env lean -DwarningAsError=true --run lean/examples/segmented-log/Returning.lean
lake env lean -DwarningAsError=true --run lean/examples/segmented-log/Stream.lean
lake env lean -DwarningAsError=true --run lean/examples/sharding/Lookup.lean
lake env lean -DwarningAsError=true --run lean/examples/sharding/Districts.lean
lake env lean -DwarningAsError=true --run lean/examples/sharding/Routes.lean
lake env lean -DwarningAsError=true --run lean/examples/sharding/Transfer.lean
lake env lean -DwarningAsError=true --run lean/examples/swim/Probe.lean
lake env lean -DwarningAsError=true --run lean/examples/swim/Reports.lean
lake env lean -DwarningAsError=true --run lean/examples/swim/Gossip.lean
lake env lean -DwarningAsError=true --run lean/examples/swim/Exchange.lean
lake env lean -DwarningAsError=true --run lean/examples/swim/Detector.lean
lake env lean -DwarningAsError=true --run lean/examples/swim/Wire.lean
lake env lean -DwarningAsError=true --run lean/examples/swim/Pace.lean
lake env lean -DwarningAsError=true --run lean/examples/swim/Confirm.lean
lake env lean -DwarningAsError=true --run lean/examples/swim/Buddy.lean
lake env lean -DwarningAsError=true --run lean/examples/zab/Printer.lean
lake env lean -DwarningAsError=true lean/examples/recipes/Revision.lean

readonly OUT=.lake/build/smoke-cmake
cmake -S tests -B "${OUT}" \
  -DQUORUMKIT_BUILD_BPCON="${QUORUMKIT_BUILD_BPCON:-OFF}" \
  -DQUORUMKIT_BUILD_SWIM="${QUORUMKIT_BUILD_SWIM:-OFF}"
cmake --build "${OUT}" --parallel
ctest --test-dir "${OUT}" --output-on-failure

"${OUT}/abd_candidates" > "${OUT}/register.case"
lake env lean -DwarningAsError=true --run lean/examples/history_checks/Register.lean \
  "${OUT}/register.case"

# Move the same district on the model journal and the native Raft driver.
python3 -B tests/simulation/storage/district.py model native
