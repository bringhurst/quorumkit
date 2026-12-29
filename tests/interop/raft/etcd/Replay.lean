import Lean.Data.Json
import Lean.Elab.Deriving.FromToJson
import QuorumKit.Raft.Replica

/-!
# Can we recover both names after a restart?

The old database lists Dave as goose 1042. The voter restarts and saves
both corrections. Which log entries will etcd need to recover Shirley?
Predict its new term, vote and commit index. Leave the last entry out of
the first append to a simulated follower. Send the whole batch next.
Only the last entry should need a write. See Raft Figure 2 and §§5.2–5.4.
-/

open Lean QuorumKit.Raft

private structure Entry where
  index : Nat
  term : UInt64
  record : String
  deriving FromJson, ToJson

private structure Image where
  term : UInt64
  vote : UInt64
  committed : Nat
  entries : List Entry
  deriving FromJson, ToJson

private structure Input where
  before : Image
  suffix : List Entry
  deriving FromJson

private def lead (start : ReplicaState) (self : UInt64) (batch : List Entry) :
    Except String ReplicaState := do
  let limit := UInt64.ofNat (UInt64.size - 1)
  let some leader := beginCampaign start (.stable [self]) self limit
    | throw "The voter could not start an election"

  batch.foldlM (init := leader) fun state entry => do
    let some next := appendLocal state limit
      | throw s!"Could not append entry {entry.index}"

    unless next.hard.lastLogIndex.toNat = entry.index ∧ next.hard.lastLogTerm = entry.term do
      throw s!"Wrong position for entry {entry.index} in term {entry.term}"

    return next

private def follow (start : ReplicaState) (before : Image) (suffix : List Entry)
    (term : UInt64) (committed : Nat) : Except String (List Entry) := do
  let log : LogView UInt64 := ⟨0, 0, before.entries.map Entry.term, before.committed⟩
  let batch : AppendRequest UInt64 :=
    ⟨before.committed, start.hard.lastLogTerm, suffix.map Entry.term, committed⟩

  -- Try the wrong previous term first. A rejection still teaches the
  -- follower the new term and clears its old vote.
  let (follower, bad) := receiveAppend start term log { batch with prevTerm := term }
  unless bad.isNone ∧ follower.hard.term = term ∧ follower.hard.votedFor.isNone do
    throw "Wrong response to a mismatched log"

  -- The follower can commit only the entries it has matched.
  let (next, first) := receiveAppend follower term log { batch with entries := batch.entries.dropLast }
  let some first := first | throw "Rejected the short batch"

  let partialLog := first.log.apply before.entries suffix.dropLast
  unless first.committed + 1 = committed ∧ first.committed = partialLog.length ∧
      next.hard.lastLogIndex.toNat = partialLog.length do
    throw "The first commit should stop one entry short"

  let savedLog : LogView UInt64 := ⟨0, 0, partialLog.map Entry.term, first.committed⟩
  let (last, retry) := receiveAppend next term savedLog batch
  let some retry := retry | throw "Rejected the retry"

  unless retry.log.keep = partialLog.length ∧ retry.log.skip + 1 = suffix.length ∧
      retry.committed = committed ∧ last.hard.lastLogIndex.toNat = committed do
    throw "The retry should add just the last entry"

  return retry.log.apply partialLog suffix

private def replay (input : Input) : Except String Image := do
  let { before, suffix } := input
  let some tip := before.entries.getLast? | throw "Missing initial log"

  unless tip.index = before.committed ∧ 2 ≤ suffix.length do
    throw "Expected a committed log and two new writes"

  let start : ReplicaState := {
    hard := ⟨before.term, some before.vote, tip.term, tip.index.toUInt64⟩
    role := .follower }
  let leader ← lead start before.vote suffix
  let some vote := leader.hard.votedFor | throw "Missing self vote"

  -- The stock voter has already saved every entry in this batch.
  let saved := fun peer => if peer = before.vote then leader.hard.lastLogIndex.toNat else 0
  let committed := commitAsLeader leader saved before.committed (suffix.map fun e => (e.index, e.term))
  let entries ← follow start before suffix leader.hard.term committed

  return ⟨leader.hard.term, vote, committed, entries⟩

def main : IO Unit := do
  let input ← (← IO.getStdin).readToEnd
  let output ← IO.ofExcept (Json.parse input >>= fromJson? >>= replay)
  IO.println (toJson output).compress
