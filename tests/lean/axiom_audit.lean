import Lean.Elab.Command
import Lean.Util.CollectAxioms
import QuorumKit
import QuorumKit.ABD.History
import QuorumKit.AtomicCommit.History
import QuorumKit.BPCon.History.Save
import QuorumKit.Foundation.Overlap
import QuorumKit.HistoryChecks.Proofs
import QuorumKit.Paxos.History
import QuorumKit.Paxos.History.Fast.Native
import QuorumKit.Paxos.History.Fast.Reachable
import QuorumKit.Paxos.History.Ring
import QuorumKit.Placement.History
import QuorumKit.Raft.History
import QuorumKit.SegmentedLog.History
import QuorumKit.Sharding.History
import QuorumKit.Specification.Storage
import QuorumKit.SWIM.History
import QuorumKit.Zab.History

/-!
# What did we check?

An axiom scan can miss a whole proof if nobody imports its file. Start
with the files on disk, find each one in Lean's environment and check
its imports. Then inspect the declarations each module contributed.
-/

open Lean

-- The direct log must build on its own. Match the variant in all
-- three places where it can appear in a module name.
private def variant (kind name : Name) : Bool :=
  [`QuorumKit.Paxos, `QuorumKit.Paxos.History, `QuorumKit.Paxos.Native].any
    fun root => (root ++ kind).isPrefixOf name

private def allowedImport (source target : Name) : Bool :=
  let foundation := Name.isPrefixOf `QuorumKit.Foundation
  let specification := Name.isPrefixOf `QuorumKit.Specification
  let checks := Name.isPrefixOf `QuorumKit.HistoryChecks
  let proof := Name.isPrefixOf `QuorumKit.HistoryChecks.Proofs
  let exportRule := Name.isPrefixOf `QuorumKit.HistoryChecks.Native

  -- Keep the math and the caller's contract independent. A history proof
  -- can use both to show how the protocol meets that contract.
  if foundation source then foundation target
  else if specification source then specification target
  else if checks source then
    foundation target || (proof source && specification target) ||
      (checks target && (!proof target || proof source) &&
        (!exportRule target || source == `QuorumKit.HistoryChecks.Proofs.Native))
  else if source == `QuorumKit && [`QuorumKit.Paxos.Native.Fast, `QuorumKit.Paxos.Native.Ring].contains target then true
  else if [`Ring, `Fast].any (fun k => variant k target && !variant k source) then false
  else if source == `QuorumKit &&
      [`QuorumKit.AtomicCommit, `QuorumKit.BPCon, `QuorumKit.Placement, `QuorumKit.SegmentedLog,
        `QuorumKit.Sharding, `QuorumKit.SWIM, `QuorumKit.Zab].any (·.isPrefixOf target) then false
  else if Name.isPrefixOf `QuorumKit.BPCon.Native source &&
      Name.isPrefixOf `QuorumKit.BPCon.Native target then true
  else [`QuorumKit.ABD, `QuorumKit.AtomicCommit, `QuorumKit.BPCon, `QuorumKit.Paxos,
      `QuorumKit.Placement, `QuorumKit.Raft, `QuorumKit.SegmentedLog, `QuorumKit.Sharding,
      `QuorumKit.SWIM, `QuorumKit.Zab].any fun protocol =>
    let native := protocol ++ `Native
    let history := Name.isPrefixOf (protocol ++ `History)
    let localRule := Name.isPrefixOf protocol

    if source == `QuorumKit then target == protocol || target == native
    else if history source then localRule target || foundation target || specification target
    else localRule source && (foundation target ||
      (localRule target && !history target && !native.isPrefixOf target))

-- Does a reader need to know how many votes A got to compare two logs?
#guard !allowedImport `QuorumKit.Specification.ReplicatedLog `QuorumKit.Foundation.Majority
#guard !allowedImport `QuorumKit.Foundation.Majority `QuorumKit.Specification.ReplicatedLog
#guard !allowedImport `QuorumKit.Foundation.Majority `QuorumKit.Raft.Configuration
#guard !allowedImport `QuorumKit.Specification.ReplicatedLog `QuorumKit.Raft.Configuration
#guard allowedImport `QuorumKit.Raft.Configuration `QuorumKit.Foundation.Majority
#guard !allowedImport `QuorumKit.Raft.Configuration `QuorumKit.Specification.ReplicatedLog
#guard allowedImport `QuorumKit.Raft.History.Commit.CommitAgreement `QuorumKit.Specification.ReplicatedLog
#guard allowedImport `QuorumKit.Paxos.History.Log `QuorumKit.Specification.ReplicatedLog

-- A checker sees the calls. Only its proof needs the caller's contract.
#guard allowedImport `QuorumKit.HistoryChecks.AtomicRegister `QuorumKit.Foundation.BigEndian
#guard allowedImport `QuorumKit.HistoryChecks.Native `QuorumKit.HistoryChecks.AtomicRegister
#guard allowedImport `QuorumKit.HistoryChecks.Proofs.Native `QuorumKit.HistoryChecks.Native
#guard allowedImport `QuorumKit.HistoryChecks.Proofs.AtomicRegister `QuorumKit.Specification.AtomicRegister
#guard !allowedImport `QuorumKit.HistoryChecks.AtomicRegister `QuorumKit.Specification.AtomicRegister
#guard !allowedImport `QuorumKit.HistoryChecks.AtomicRegister `QuorumKit.HistoryChecks.Proofs
#guard !allowedImport `QuorumKit.HistoryChecks.Native `QuorumKit.HistoryChecks.Proofs.Native
#guard !allowedImport `QuorumKit.HistoryChecks.AtomicRegister `QuorumKit.HistoryChecks.Native
#guard !allowedImport `QuorumKit.HistoryChecks.Proofs `QuorumKit.ABD.History
#guard !allowedImport `QuorumKit.ABD.History `QuorumKit.HistoryChecks.AtomicRegister
#guard !allowedImport `QuorumKit `QuorumKit.HistoryChecks.Native

-- Participants share a decision contract with Paxos.
#guard !allowedImport `QuorumKit `QuorumKit.AtomicCommit
#guard !allowedImport `QuorumKit `QuorumKit.AtomicCommit.Native
#guard !allowedImport `QuorumKit.AtomicCommit.TwoPhase `QuorumKit.AtomicCommit.History
#guard !allowedImport `QuorumKit.AtomicCommit.TwoPhase `QuorumKit.Specification.AtomicCommit
#guard !allowedImport `QuorumKit.AtomicCommit.History `QuorumKit.Paxos.History
#guard !allowedImport `QuorumKit.Sharding.History `QuorumKit.AtomicCommit.TwoPhase
#guard allowedImport `QuorumKit.AtomicCommit.History `QuorumKit.Specification.AtomicCommit

-- A placement plan cannot change a voter list.
#guard !allowedImport `QuorumKit `QuorumKit.Placement
#guard !allowedImport `QuorumKit `QuorumKit.Placement.Native
#guard !allowedImport `QuorumKit.Placement.Selection `QuorumKit.Placement.History
#guard !allowedImport `QuorumKit.Placement.Selection `QuorumKit.Specification.Storage
#guard !allowedImport `QuorumKit.Placement.History `QuorumKit.Raft.History
#guard !allowedImport `QuorumKit.Raft.History `QuorumKit.Placement.Selection
#guard allowedImport `QuorumKit.Placement.History `QuorumKit.Specification.Storage

-- A data ACK has no vote in a metadata decision.
#guard !allowedImport `QuorumKit `QuorumKit.SegmentedLog
#guard !allowedImport `QuorumKit `QuorumKit.SegmentedLog.Native
#guard !allowedImport `QuorumKit.SegmentedLog.Active `QuorumKit.SegmentedLog.History
#guard !allowedImport `QuorumKit.SegmentedLog.Active `QuorumKit.Specification.ReplicatedLog
#guard !allowedImport `QuorumKit.SegmentedLog.History `QuorumKit.Raft.History
#guard !allowedImport `QuorumKit.Sharding.History `QuorumKit.SegmentedLog.Active
#guard allowedImport `QuorumKit.SegmentedLog.History `QuorumKit.Specification.ReplicatedLog

-- A key's shard has its own history and no place in the native archive.
#guard !allowedImport `QuorumKit `QuorumKit.Sharding
#guard !allowedImport `QuorumKit `QuorumKit.Sharding.Native
#guard !allowedImport `QuorumKit.Sharding.Arc `QuorumKit.Sharding.History
#guard !allowedImport `QuorumKit.Sharding.Arc `QuorumKit.Specification.Storage
#guard !allowedImport `QuorumKit.Sharding.History `QuorumKit.Raft.History
#guard !allowedImport `QuorumKit.Raft.Configuration `QuorumKit.Sharding.Arc
#guard allowedImport `QuorumKit.Sharding.History `QuorumKit.Specification.Storage

-- A missed probe gives the observer no votes in any protocol.
#guard !allowedImport `QuorumKit `QuorumKit.SWIM
#guard !allowedImport `QuorumKit `QuorumKit.SWIM.Native
#guard !allowedImport `QuorumKit.SWIM.Probe `QuorumKit.SWIM.History
#guard !allowedImport `QuorumKit.SWIM.Probe `QuorumKit.Raft.Vote
#guard !allowedImport `QuorumKit.SWIM.History `QuorumKit.Paxos.History
#guard !allowedImport `QuorumKit.Raft `QuorumKit.SWIM
#guard !allowedImport `QuorumKit.Paxos `QuorumKit.SWIM.Probe
#guard !allowedImport `QuorumKit.ABD.History `QuorumKit.SWIM.History
#guard !allowedImport `QuorumKit.BPCon.Native `QuorumKit.SWIM
#guard !allowedImport `QuorumKit.Zab `QuorumKit.SWIM
#guard allowedImport `QuorumKit.SWIM `QuorumKit.SWIM.Probe
#guard allowedImport `QuorumKit.SWIM.History `QuorumKit.SWIM

-- The printer and the Raft log share a contract. Zab runs in Lean only.
#guard !allowedImport `QuorumKit `QuorumKit.Zab
#guard !allowedImport `QuorumKit.Zab.Broadcast `QuorumKit.Raft.Configuration
#guard !allowedImport `QuorumKit.Raft.History `QuorumKit.Zab.Broadcast
#guard !allowedImport `QuorumKit.Zab.Broadcast `QuorumKit.Specification.ReplicatedLog
#guard !allowedImport `QuorumKit.Zab.Broadcast `QuorumKit.Zab.History
#guard allowedImport `QuorumKit.Zab.History `QuorumKit.Specification.ReplicatedLog

-- Each protocol can use the same math. Its rules and proofs stay local.
#guard !allowedImport `QuorumKit `QuorumKit.BPCon.History.PCon
#guard !allowedImport `QuorumKit `QuorumKit.BPCon
#guard !allowedImport `QuorumKit `QuorumKit.BPCon.Native
#guard !allowedImport `QuorumKit `QuorumKit.BPCon.Native.Records
#guard !allowedImport `QuorumKit.BPCon.Native.Records `QuorumKit.BPCon.History.Records
#guard !allowedImport `QuorumKit.BPCon.Acceptor `QuorumKit.BPCon.Native.Records
#guard !allowedImport `QuorumKit.BPCon.Native.Records `QuorumKit.Paxos.Native
#guard allowedImport `QuorumKit.BPCon.Native `QuorumKit.BPCon.Native.Records
#guard allowedImport `QuorumKit.BPCon.Native.Records `QuorumKit.BPCon.Native.Encoding
#guard !allowedImport `QuorumKit.BPCon.Native `QuorumKit.BPCon.History.Native
#guard !allowedImport `QuorumKit.BPCon.Acceptor `QuorumKit.BPCon.Native
#guard allowedImport `QuorumKit.BPCon.Native `QuorumKit.BPCon.Acceptor
#guard allowedImport `QuorumKit.BPCon.History.Native `QuorumKit.BPCon.Native
#guard !allowedImport `QuorumKit.BPCon.Justification `QuorumKit.BPCon.History.PCon
#guard !allowedImport `QuorumKit.BPCon.Justification `QuorumKit.Paxos.Quorum
#guard !allowedImport `QuorumKit.BPCon.Quorum `QuorumKit.Specification.Consensus
#guard !allowedImport `QuorumKit.Specification.Consensus `QuorumKit.BPCon.History.Consensus
#guard !allowedImport `QuorumKit.Specification.Consensus `QuorumKit.Paxos.History.Consensus
#guard !allowedImport `QuorumKit.Paxos.History.Consensus `QuorumKit.BPCon.History.Consensus
#guard !allowedImport `QuorumKit.BPCon.History.Consensus `QuorumKit.Paxos.History.Consensus
#guard allowedImport `QuorumKit.BPCon.History.Justification `QuorumKit.BPCon.Justification
#guard !allowedImport `QuorumKit.BPCon.History.PCon `QuorumKit.Paxos.History.Agreement
#guard !allowedImport `QuorumKit.Paxos.History `QuorumKit.BPCon.History.PCon
#guard !allowedImport `QuorumKit.BPCon.Native `QuorumKit.BPCon.History.PCon
#guard allowedImport `QuorumKit.BPCon.History.PCon `QuorumKit.BPCon.History.PCon.Steps
#guard !allowedImport `QuorumKit.ABD.Client `QuorumKit.ABD.History.Read
#guard !allowedImport `QuorumKit.ABD.Server `QuorumKit.Specification.AtomicRegister
#guard !allowedImport `QuorumKit.ABD.History.Read `QuorumKit.Paxos.Quorum
#guard !allowedImport `QuorumKit.Raft.Vote `QuorumKit.ABD.Server
#guard !allowedImport `QuorumKit.Paxos.Acceptor `QuorumKit.Raft.Vote
#guard !allowedImport `QuorumKit.Raft.History `QuorumKit.Paxos.History
#guard !allowedImport `QuorumKit.Paxos.Native `QuorumKit.Paxos.History.Agreement
#guard !allowedImport `QuorumKit.Paxos.Proposer `QuorumKit.Specification.ReplicatedLog
#guard !allowedImport `QuorumKit `QuorumKit.Paxos.Ring
#guard !allowedImport `QuorumKit `QuorumKit.Paxos.History.Ring
#guard !allowedImport `QuorumKit.Paxos.Native `QuorumKit.Paxos.Native.Ring
#guard !allowedImport `QuorumKit.Paxos `QuorumKit.Paxos.Ring
#guard allowedImport `QuorumKit `QuorumKit.Paxos.Native.Ring
#guard allowedImport `QuorumKit.Paxos.Native.Ring `QuorumKit.Paxos.Ring
#guard !allowedImport `QuorumKit.Paxos.History `QuorumKit.Paxos.History.Ring
#guard !allowedImport `QuorumKit.Paxos.Ring `QuorumKit.Paxos.History.Ring.Steps
#guard !allowedImport `QuorumKit.Paxos.Native.Ring `QuorumKit.Paxos.History.Ring
#guard !allowedImport `QuorumKit.Paxos.Ring `QuorumKit.Paxos.Native.Ring
#guard allowedImport `QuorumKit.Paxos.History.Ring `QuorumKit.Paxos.History.Reachable

#guard allowedImport `QuorumKit `QuorumKit.Paxos.Native.Fast
#guard allowedImport `QuorumKit.Paxos.Native.Fast `QuorumKit.Paxos.Fast
#guard !allowedImport `QuorumKit.Paxos.Native.Fast `QuorumKit.Paxos.History.Fast
#guard !allowedImport `QuorumKit `QuorumKit.Paxos.Fast
#guard !allowedImport `QuorumKit `QuorumKit.Paxos.History.Fast
#guard !allowedImport `QuorumKit.Paxos `QuorumKit.Paxos.Fast
#guard !allowedImport `QuorumKit.Paxos.History `QuorumKit.Paxos.History.Fast
#guard !allowedImport `QuorumKit.Paxos.Native `QuorumKit.Paxos.Native.Fast
#guard !allowedImport `QuorumKit.Paxos.Fast `QuorumKit.Paxos.History.Fast
#guard !allowedImport `QuorumKit.Paxos.Fast `QuorumKit.Paxos.Native.Fast
#guard !allowedImport `QuorumKit.Paxos.Ring `QuorumKit.Paxos.Fast
#guard !allowedImport `QuorumKit.Paxos.History.Fast `QuorumKit.Paxos.History.Ring
#guard !allowedImport `QuorumKit.Paxos.History.Ring `QuorumKit.Paxos.History.Fast
#guard allowedImport `QuorumKit.Paxos.Fast `QuorumKit.Paxos.Quorum
#guard allowedImport `QuorumKit.Paxos.History.Fast `QuorumKit.Paxos.Fast

run_cmd do
  let env ← getEnv

  -- Check every edge. An indirect dependency crosses the same boundary.
  for path in ← System.FilePath.walkDir "lean" do
    unless path.extension == some "lean" do continue

    -- test.sh runs the standalone programs. Keep them out of every
    -- library import, including imports from proof modules.
    if path.components.take 2 == ["lean", "examples"] then continue

    let source ← moduleNameOfFileName path (some "lean")
    let some idx := env.getModuleIdx? source
      | throwError "Verification missed {source}"

    unless (`QuorumKit).isPrefixOf source do
      throwError "Module {source} falls outside the QuorumKit audit"

    for dep in env.header.moduleData[idx]!.imports do
      if (`examples).isPrefixOf dep.module ||
          ((`QuorumKit).isPrefixOf dep.module && !allowedImport source dep.module) then
        throwError "{source} cannot import {dep.module}"

  let allowed := #[`propext, `Classical.choice, `Quot.sound]
  let mut checked : Nat := 0

  -- A file may prove a theorem in another namespace. Follow its defining module.
  for (name, _) in env.constants.toList do
    let some moduleIdx := env.getModuleIdxFor? name | continue
    if Name.isPrefixOf `QuorumKit env.header.moduleNames[moduleIdx.toNat]! then
      checked := checked + 1
      for axiomName in ← collectAxioms name do
        unless allowed.contains axiomName do
          Lean.logError m!"{name} depends on {axiomName}"

  if checked == 0 then
    throwError "No QuorumKit declarations checked"

  Lean.logInfo m!"Checked axioms for {checked} QuorumKit declarations"
