import QuorumKit.Raft.History.Model.LogTransitions

/-!
# Interrupted append delivery

The receiver writes a higher term and clears its old vote before
changing the log. The store removes the old suffix from the end before
writing replacement entries. A failed cut can leave a shorter prefix of
the old log that still extends past the planned cut. Once the cut is on
disk, only complete replacement records count toward the recovered tip.

A stopped replica clears its campaign, matches, and commit index. It sends
no reply. After restart, votes use the tip of the surviving log.
-/

namespace QuorumKit.Raft.History

inductive AppendDisk where
  | unchanged
  | termAndVote
  /-- This many old entries survived before the store reached the cut. -/
  | cut (kept : Nat)
  /-- The cut and this many complete replacement records survived. -/
  | suffix (written : Nat)

def Node.afterLogWriteFailure (node : Node) (append : Append) (entries : List Entry) : Node :=
  let hard := { (node.planReceive append).1 with
    lastLogTerm := (entries.map Entry.term).getLastD 0
    lastLogIndex := UInt64.ofNat entries.length }
  { node.afterCrash with hard, entries }

def Node.interruptedEdit (node : Node) (append : Append) (edit : AppendEdit) (written : Nat) : Node :=
  node.afterLogWriteFailure append
    (node.entries.take edit.log.keep ++ (append.request.entries.drop edit.log.skip).take written)

def Node.afterFailedAppend (node : Node) (append : Append) (disk : AppendDisk) : Option Node :=
  let (hard, plan) := node.planReceive append
  let changed := hard.term != node.hard.term || hard.votedFor != node.hard.votedFor
  match disk with
  | .unchanged =>
    -- A crash can interrupt a write only if the request gives the host something to write.
    -- A matching heartbeat may leave the disk alone.
    if changed || plan.any (fun edit => edit.log.skip < append.request.entries.length) then
      some node.afterCrash
    else none
  | .termAndVote =>
    if changed then
      some { node.afterCrash with hard := { node.hard with term := hard.term, votedFor := hard.votedFor } }
    else none
  | .cut kept => do
    let edit ← plan
    if edit.log.keep < kept ∧ kept < node.entries.length then
      some (node.afterLogWriteFailure append (node.entries.take kept))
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

/-- The steps between two points in a history that can interrupt an
append. Past events can be traced across failures without inventing
successful deliveries. -/
inductive StorageContinues (voters : List Peer) (earlier : Cluster) : Cluster → Prop where
  | here : StorageContinues voters earlier earlier
  | next {before after : Cluster} (prior : StorageContinues voters earlier before) (action : Action)
      (taken : step voters before action = some after) : StorageContinues voters earlier after
  | appendFailure {before after : Cluster} (prior : StorageContinues voters earlier before) (slot : Nat)
      (disk : AppendDisk) (taken : failAppend before slot disk = some after) : StorageContinues voters earlier after

theorem Continues.with_storage {voters before after} (later : Continues voters before after) :
    StorageContinues voters before after := by
  induction later with
  | here => exact .here
  | next _ action taken ih => exact .next ih action taken

theorem StorageContinues.trans {voters a b c} (first : StorageContinues voters a b)
    (second : StorageContinues voters b c) : StorageContinues voters a c := by
  induction second with
  | here => exact first
  | next _ action taken ih => exact .next ih action taken
  | appendFailure _ slot disk taken ih => exact .appendFailure ih slot disk taken

theorem StorageContinues.reached {voters before after} (later : StorageContinues voters before after)
    (earlier : StorageReached voters before) : StorageReached voters after := by
  induction later with
  | here => exact earlier
  | next _ action taken ih => exact .next ih action taken
  | appendFailure _ slot disk taken ih => exact .appendFailure ih slot disk taken

theorem failed_cut {node stopped : Node} {append : Append} {kept : Nat}
    (failed : node.afterFailedAppend append (.cut kept) = some stopped) :
    (∃ edit, (node.planReceive append).2 = some edit ∧ edit.log.keep < kept) ∧
      stopped = node.afterLogWriteFailure append (node.entries.take kept) := by
  cases planned : (node.planReceive append).2 with
  | none => simp [Node.afterFailedAppend, planned] at failed
  | some edit =>
    simp [Node.afterFailedAppend, planned] at failed
    exact ⟨⟨edit, rfl, failed.1.1⟩, failed.2.symm⟩

/-- During the cut, recovery sees only entries from the old log. -/
theorem failed_cut_prefix {node stopped : Node} {append : Append} {kept : Nat}
    (failed : node.afterFailedAppend append (.cut kept) = some stopped) : stopped.entries <+: node.entries := by
  obtain ⟨_, rfl⟩ := failed_cut failed
  exact List.take_prefix ..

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
  -- Recover the planned edit to see how much of the incoming batch could have reached disk.
  obtain ⟨edit, planned, rfl⟩ := failed_suffix failed
  simpa [Node.interruptedEdit, Node.afterLogWriteFailure, Node.receiveAppend, planned] using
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
  | cut kept =>
    obtain ⟨_, rfl⟩ := failed_cut failed
    exact node.receiveAppend_preserves_vote append
  | suffix written =>
    obtain ⟨_, _, rfl⟩ := failed_suffix failed
    exact node.receiveAppend_preserves_vote append

/-- If an interrupted append edits the log, its term reached disk first. -/
theorem failed_append_preserves_log_or_sets_term {node stopped : Node} {append : Append} {disk : AppendDisk}
    (failed : node.afterFailedAppend append disk = some stopped) :
    stopped.entries = node.entries ∨ stopped.hard.term = append.term := by
  cases disk with
  | unchanged =>
    simp [Node.afterFailedAppend] at failed
    exact Or.inl (failed.2 ▸ rfl)
  | termAndVote =>
    simp [Node.afterFailedAppend] at failed
    exact Or.inl (failed.2 ▸ rfl)
  | cut kept =>
    obtain ⟨⟨edit, planned, _⟩, rfl⟩ := failed_cut failed
    exact Or.inr (Node.receiveAppend_accepted_term planned)
  | suffix written =>
    obtain ⟨edit, planned, rfl⟩ := failed_suffix failed
    exact Or.inr (Node.receiveAppend_accepted_term planned)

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
  | cut kept =>
    obtain ⟨_, rfl⟩ := failed_cut failed
    rfl
  | suffix written =>
    obtain ⟨_, _, rfl⟩ := failed_suffix failed
    rfl

theorem failed_append_clears_matches {node stopped : Node} {append : Append} {disk : AppendDisk}
    (failed : node.afterFailedAppend append disk = some stopped) : stopped.matchIndex = fun _ => 0 := by
  cases disk with
  | unchanged =>
    simp [Node.afterFailedAppend] at failed
    rw [← failed.2]
    rfl
  | termAndVote =>
    simp [Node.afterFailedAppend] at failed
    rw [← failed.2]
    rfl
  | cut kept =>
    obtain ⟨_, rfl⟩ := failed_cut failed
    rfl
  | suffix written =>
    obtain ⟨_, _, rfl⟩ := failed_suffix failed
    rfl

theorem failed_append_forgets_commit {node stopped : Node} {append : Append} {disk : AppendDisk}
    (failed : node.afterFailedAppend append disk = some stopped) : stopped.committed = 0 := by
  cases disk with
  | unchanged =>
    simp [Node.afterFailedAppend] at failed
    exact failed.2 ▸ rfl
  | termAndVote =>
    simp [Node.afterFailedAppend] at failed
    exact failed.2 ▸ rfl
  | cut kept =>
    obtain ⟨_, rfl⟩ := failed_cut failed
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

end QuorumKit.Raft.History
