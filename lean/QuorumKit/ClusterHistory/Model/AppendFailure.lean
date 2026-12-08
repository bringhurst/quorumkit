import QuorumKit.ClusterHistory.Model.LogTransitions

/-!
# Interrupted append delivery

The receiver writes a higher term and clears its old vote before
changing the log. An interrupted call can leave the old disk, the new
term alone, or a truncated log with part of the replacement. A stopped
replica clears its campaign, matches, and commit index. It sends no reply.

The suffix case assumes storage returns complete records at the planned
cut. The vote comparison after restart uses the tip of the surviving log.
-/

namespace QuorumKit.ClusterHistory

inductive AppendDisk where
  | unchanged
  | termAndVote
  /-- The cut and this many complete replacement records survived. -/
  | suffix (written : Nat)

def Node.interruptedEdit (node : Node) (append : Append) (edit : AppendEdit) (written : Nat) : Node :=
  let entries := node.entries.take edit.log.keep ++ (append.request.entries.drop edit.log.skip).take written
  let hard := { (node.planReceive append).1 with
    lastLogTerm := (entries.map Entry.term).getLastD 0
    lastLogIndex := UInt64.ofNat entries.length }
  { node.afterCrash with hard, entries }

def Node.afterFailedAppend (node : Node) (append : Append) (disk : AppendDisk) : Option Node :=
  let (hard, plan) := node.planReceive append
  let changed := hard.term != node.hard.term || hard.votedFor != node.hard.votedFor
  match disk with
  | .unchanged =>
    if changed || plan.any (fun edit => edit.log.skip < append.request.entries.length) then
      some node.afterCrash
    else none
  | .termAndVote =>
    if changed then
      some { node.afterCrash with hard := { node.hard with term := hard.term, votedFor := hard.votedFor } }
    else none
  | .suffix written => do
    let edit ← plan
    let replacement := append.request.entries.drop edit.log.skip
    if replacement.isEmpty || replacement.length < written then none else
      some (node.interruptedEdit append edit written)

/-- No packet is sent. The next call must reopen the failed recipient. -/
def failAppend (cluster : Cluster) (slot : Nat) (disk : AppendDisk) : Option Cluster := do
  let .append append ← cluster.network[slot]? | none
  let node := cluster.nodes append.recipient
  if !node.online then none else do
    let stopped ← node.afterFailedAppend append disk
    some (cluster.update append.recipient stopped)

/-- A history with storage failures can interleave interrupted requests
with ordinary cluster steps. After a failure the replica can restart,
receive later messages, vote, and start a new election. -/
inductive StorageReached (voters : List Peer) : Cluster → Prop where
  | initial : StorageReached voters {}
  | next {before after : Cluster} (prior : StorageReached voters before) (action : Action)
      (taken : step voters before action = some after) : StorageReached voters after
  | appendFailure {before after : Cluster} (prior : StorageReached voters before) (slot : Nat) (disk : AppendDisk)
      (taken : failAppend before slot disk = some after) : StorageReached voters after

theorem Reached.with_storage {voters cluster} (reached : Reached voters cluster) : StorageReached voters cluster := by
  induction reached with
  | initial => exact .initial
  | next _ action taken ih => exact .next ih action taken

theorem failed_suffix {node stopped : Node} {append : Append} {written : Nat}
    (failed : node.afterFailedAppend append (.suffix written) = some stopped) :
    ∃ edit, (node.planReceive append).2 = some edit ∧ stopped = node.interruptedEdit append edit written := by
  cases planned : (node.planReceive append).2 with
  | none => simp [Node.afterFailedAppend, planned] at failed
  | some edit =>
    simp [Node.afterFailedAppend, planned] at failed
    exact ⟨edit, rfl, failed.2.symm⟩

/-- Once the cut reaches disk, the surviving entries are a prefix of the
full edit. Use the full edit for comparison without sending a reply. -/
theorem failed_suffix_prefix {node stopped : Node} {append : Append} {written : Nat}
    (failed : node.afterFailedAppend append (.suffix written) = some stopped) :
    stopped.entries <+: (node.receiveAppend append).entries := by
  obtain ⟨edit, planned, rfl⟩ := failed_suffix failed
  simpa [Node.interruptedEdit, Node.receiveAppend, planned] using
    edit.log.partial_write_prefix node.entries append.request.entries written

/-- The first write raises the term or leaves it alone. It never clears
or replaces a vote within its term, even if later writes fail. -/
theorem failed_append_preserves_vote {node stopped : Node} {append : Append} {disk : AppendDisk}
    (failed : node.afterFailedAppend append disk = some stopped) :
    node.hard.term ≤ stopped.hard.term ∧
      (stopped.hard.term = node.hard.term → stopped.hard.votedFor = node.hard.votedFor) := by
  cases disk with
  | unchanged =>
    simp [Node.afterFailedAppend] at failed
    exact failed.2 ▸ ⟨UInt64.le_refl _, fun _ => rfl⟩
  | termAndVote =>
    simp [Node.afterFailedAppend] at failed
    exact failed.2 ▸ node.receiveAppend_preserves_vote append
  | suffix written =>
    obtain ⟨_, _, rfl⟩ := failed_suffix failed
    exact node.receiveAppend_preserves_vote append

theorem failed_append_ends_campaign {node stopped : Node} {append : Append} {disk : AppendDisk}
    (failed : node.afterFailedAppend append disk = some stopped) : stopped.campaign = none := by
  cases disk with
  | unchanged =>
    simp [Node.afterFailedAppend] at failed
    rw [← failed.2]
    rfl
  | termAndVote =>
    simp [Node.afterFailedAppend] at failed
    rw [← failed.2]
    rfl
  | suffix written =>
    obtain ⟨_, _, rfl⟩ := failed_suffix failed
    rfl

theorem failAppend_result {cluster after slot disk} (taken : failAppend cluster slot disk = some after) :
    ∃ append stopped, cluster.network[slot]? = some (.append append) ∧
      (cluster.nodes append.recipient).online = true ∧
      (cluster.nodes append.recipient).afterFailedAppend append disk = some stopped ∧
      after = cluster.update append.recipient stopped := by
  cases queued : cluster.network[slot]? with
  | none => simp [failAppend, queued] at taken
  | some message =>
    cases message with
    | append append =>
      cases online : (cluster.nodes append.recipient).online with
      | false => simp [failAppend, queued, online] at taken
      | true =>
        cases outcome : (cluster.nodes append.recipient).afterFailedAppend append disk with
        | none => simp [failAppend, queued, online, outcome] at taken
        | some stopped =>
          simp [failAppend, queued, online, outcome] at taken
          exact ⟨append, stopped, rfl, online, outcome, taken.symm⟩
    | request _ _ | grant _ | acknowledged _ => simp [failAppend, queued] at taken

end QuorumKit.ClusterHistory
