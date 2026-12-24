import QuorumKit.Raft.History.Log.TermOrder
import QuorumKit.Raft.History.Model.AppendFailure
import QuorumKit.Raft.History.Replication.PrefixPreservation

/-!
# Append delivery through storage

A recovered edit preserves committed entries and rebuilds the disk tip
from the surviving log. Some failures reduce to steps in the cluster
model without storage faults. A partial cut or replacement requires the
interrupted append step and its own history arguments.
-/

namespace QuorumKit.Raft.History

/-- The native core uses the same follower planner. This projects the
hard state and edit for a full log, without snapshots or windowing. -/
theorem receiveAppend_projects (state : ReplicaState) (node : Node) (append : Append)
    (hard : state.hard = node.hard) :
    let (next, edit) := receiveAppend state append.term (node.log.mapEntries Entry.term)
      (append.request.mapEntries Entry.term)
    (next.hard, edit) = node.planReceive append := by
  by_cases stale : append.term < node.hard.term
  · simp [receiveAppend, Node.planReceive, stepAppend, hard, stale]
  · simp [receiveAppend, Node.planReceive, hard, stale]

/-- The write can stop straight after the cut. The old committed prefix
stays on disk even though the replica forgets its commit index. -/
theorem failed_append_keeps_commit {node stopped : Node} {append : Append} {disk : AppendDisk}
    (failed : node.afterFailedAppend append disk = some stopped) :
    node.entries.take node.committed <+: stopped.entries := by
  cases disk with
  | unchanged =>
    simp [Node.afterFailedAppend] at failed
    exact failed.2 ▸ List.take_prefix ..
  | termAndVote =>
    simp [Node.afterFailedAppend] at failed
    exact failed.2 ▸ List.take_prefix ..
  | cut kept =>
    obtain ⟨⟨edit, planned, short⟩, rfl⟩ := failed_cut failed
    have keep := planAppend_keeps_committed_on_disk Entry.term node.log append.request edit
      (node.planReceive_edit planned)
    simp only [Node.log, commandLog, Nat.sub_zero] at keep
    have saved := List.take_prefix_take_left (l := node.entries) (Nat.le_trans keep (Nat.le_of_lt short))
    rw [← List.take_take, List.take_length] at saved
    exact saved
  | suffix written =>
    -- Start with the edit that the follower intended to write. A cut can leave only part of
    -- the new suffix on disk.
    obtain ⟨edit, planned, rfl⟩ := failed_suffix failed
    simpa [Node.interruptedEdit, Node.afterLogWriteFailure, Node.log, commandLog] using
      planAppend_partial_write_keeps_committed Entry.term node.log append.request edit (node.planReceive_edit planned)
        written

private theorem drop_prefix {α : Type} {xs ys : List α} (shared : xs <+: ys) (count : Nat) :
    xs.drop count <+: ys.drop count := by
  obtain ⟨tail, rfl⟩ := shared
  rw [List.drop_append]
  exact List.prefix_append _ _

private theorem append_keeps_shared_cut {node sender : Node} {append : Append} {edit : AppendEdit}
    {senderId recipient : Peer} {prev count : Nat} {common : List Entry}
    (made : sender.makeAppend senderId recipient prev count = some append)
    (localHas : common <+: node.entries) (senderHas : common <+: sender.entries ∨ sender.entries <+: common)
    (planned : (node.planReceive append).2 = some edit) : common <+: node.entries.take edit.log.keep := by
  obtain ⟨_, _, _, _, batch⟩ := Node.makeAppend_source made
  have shared : common.drop append.request.prevIndex <+: append.request.entries ∨
      append.request.entries <+: common.drop append.request.prevIndex := by
    rw [batch]
    rcases senderHas with longer | shorter
    · exact List.prefix_or_prefix_of_prefix (drop_prefix longer _) (List.take_prefix _ _)
    · exact Or.inr ((List.take_prefix _ _).trans (drop_prefix shorter _))
  exact planAppend_keeps_comparable_on_disk Entry.term node.log append.request localHas
    (by simpa [Node.log, commandLog] using shared) (node.planReceive_edit planned)

/-- A batch from a sender with a compatible log leaves the common
prefix in place even if the receiver has not learned its commit. -/
theorem Node.receiveAppend_keeps_shared_prefix {node sender : Node} {append : Append}
    {senderId recipient : Peer} {prev count : Nat} {common : List Entry}
    (made : sender.makeAppend senderId recipient prev count = some append)
    (localHas : common <+: node.entries) (senderHas : common <+: sender.entries ∨ sender.entries <+: common) :
    common <+: (node.receiveAppend append).entries := by
  cases planned : (node.planReceive append).2 with
  | none => simpa [Node.receiveAppend, planned] using localHas
  | some edit =>
    have kept := append_keeps_shared_cut made localHas senderHas planned
    simp only [Node.receiveAppend, planned, LogEdit.apply]
    exact List.prefix_append_of_prefix kept

/-- An interrupted write also leaves the common prefix in place. -/
theorem failed_append_keeps_shared_prefix {node sender stopped : Node} {append : Append} {disk : AppendDisk}
    {senderId recipient : Peer} {prev count : Nat} {common : List Entry}
    (made : sender.makeAppend senderId recipient prev count = some append)
    (localHas : common <+: node.entries) (senderHas : common <+: sender.entries ∨ sender.entries <+: common)
    (failed : node.afterFailedAppend append disk = some stopped) : common <+: stopped.entries := by
  cases disk with
  | unchanged =>
    simp [Node.afterFailedAppend] at failed
    exact failed.2 ▸ localHas
  | termAndVote =>
    simp [Node.afterFailedAppend] at failed
    exact failed.2 ▸ localHas
  | cut count =>
    obtain ⟨⟨edit, planned, short⟩, rfl⟩ := failed_cut failed
    exact (append_keeps_shared_cut made localHas senderHas planned).trans (List.take_prefix_take_left (Nat.le_of_lt short))
  | suffix written =>
    obtain ⟨edit, planned, rfl⟩ := failed_suffix failed
    exact List.prefix_append_of_prefix (append_keeps_shared_cut made localHas senderHas planned)

/-- A failed same-term replay preserves an earlier proposal even when
it reaches the cut and writes none of the replacement batch. -/
theorem failed_same_term_append_keeps_proposal {voters before append stopped disk} (reached : StorageReached voters before)
    (queued : Message.append append ∈ before.network) (write : Proposal) (member : write ∈ before.proposals)
    (sameTerm : append.term = write.entry.term)
    (localHas : write.prior ++ [write.entry] <+: (before.nodes append.recipient).entries)
    (failed : (before.nodes append.recipient).afterFailedAppend append disk = some stopped) :
    write.prior ++ [write.entry] <+: stopped.entries := by
  obtain ⟨_, _, _, ⟨_, _, made⟩, compatible⟩ :=
    reached.same_term_send_comparable_proposal queued write member sameTerm
  exact failed_append_keeps_shared_prefix made localHas compatible failed

private theorem append_delivered {voters cluster append} {slot : Nat} (reached : Reached voters cluster)
    (queued : cluster.network[slot]? = some (.append append)) (online : (cluster.nodes append.recipient).online = true) :
    Reached voters (cluster.handleAppend append) :=
  .next reached (.append slot) (by simp [step, queued, online])

private theorem append_stopped {voters cluster append stopped disk} {slot : Nat}
    (reached : StorageReached voters cluster) (queued : cluster.network[slot]? = some (.append append))
    (online : (cluster.nodes append.recipient).online = true)
    (failed : (cluster.nodes append.recipient).afterFailedAppend append disk = some stopped) :
    StorageReached voters (cluster.update append.recipient stopped) :=
  reached.appendFailure slot disk (by simp [failAppend, queued, online, failed])

/-- A disk recovered from an interrupted append has ordered terms and the
correct last index and term for its next vote comparison. The tip names
the last record that survived. -/
theorem failed_append_recovers_log {voters cluster append stopped disk} {slot : Nat}
    (reached : StorageReached voters cluster) (queued : cluster.network[slot]? = some (.append append))
    (online : (cluster.nodes append.recipient).online = true)
    (failed : (cluster.nodes append.recipient).afterFailedAppend append disk = some stopped) :
    stopped.HasDiskTip ∧ OrderedTerms stopped.hard.term stopped.entries := by
  have later := append_stopped reached queued online failed
  simpa [Cluster.update] using And.intro (later.disk_tip append.recipient) (later.disk_terms append.recipient)

private theorem interruptedEdit_full {node : Node} {append : Append} {edit : AppendEdit}
    (planned : (node.planReceive append).2 = some edit) (tip : (node.receiveAppend append).HasDiskTip) :
    node.interruptedEdit append edit (append.request.entries.drop edit.log.skip).length =
      (node.receiveAppend append).afterCrash := by
  let recovered := node.interruptedEdit append edit (append.request.entries.drop edit.log.skip).length
  let complete := node.receiveAppend append
  have entries : recovered.entries = complete.entries := by
    simp only [recovered, complete, Node.interruptedEdit, Node.afterLogWriteFailure, Node.receiveAppend, LogEdit.apply, planned,
      List.take_length]

  -- Translate the surviving list length into the fixed-width index the replica reads on
  -- restart.
  have index : UInt64.ofNat complete.entries.length = complete.hard.lastLogIndex := by
    simpa using congrArg UInt64.ofNat tip.index.symm
  change { node.afterCrash with entries := recovered.entries, hard := { complete.hard with
    lastLogTerm := (recovered.entries.map Entry.term).getLastD 0
    lastLogIndex := UInt64.ofNat recovered.entries.length } } = complete.afterCrash
  rw [entries, ← tip.term, index]
  rfl

/-- Each recovered entry came from a proposal at that index. The
interrupted call does not create a proposal or send a reply. -/
theorem failed_append_was_proposed {voters cluster append stopped disk}
    (reached : StorageReached voters cluster) {slot : Nat}
    (queued : cluster.network[slot]? = some (.append append)) (online : (cluster.nodes append.recipient).online = true)
    (failed : (cluster.nodes append.recipient).afterFailedAppend append disk = some stopped)
    {offset : Nat} {entry : Entry} (present : stopped.entries[offset]? = some entry) :
    Issued cluster.proposals offset entry :=
  (append_stopped reached queued online failed).replica_entry_was_proposed append.recipient offset entry
    (by simpa [Cluster.update] using present)

theorem failed_suffix_was_proposed {voters cluster append stopped written}
    (reached : Reached voters cluster) {slot : Nat}
    (queued : cluster.network[slot]? = some (.append append)) (online : (cluster.nodes append.recipient).online = true)
    (failed : (cluster.nodes append.recipient).afterFailedAppend append (.suffix written) = some stopped)
    {offset : Nat} {entry : Entry} (present : stopped.entries[offset]? = some entry) :
    Issued cluster.proposals offset entry :=
  failed_append_was_proposed reached.with_storage queued online failed present

/-- An interrupted request cannot publish an append reply. -/
theorem failed_append_sends_nothing {cluster after slot disk} (taken : failAppend cluster slot disk = some after) :
    after.network = cluster.network := by
  obtain ⟨_, _, _, _, _, rfl⟩ := failAppend_result taken
  rfl

/-- Neither a commit notice nor any live replication state reaches a
stopped replica. Restart must learn commit again before applying. -/
theorem failed_append_stops {cluster after slot disk append} (queued : cluster.network[slot]? = some (.append append))
    (taken : failAppend cluster slot disk = some after) :
    (after.nodes append.recipient).online = false ∧ (after.nodes append.recipient).committed = 0 := by
  obtain ⟨packet, stopped, same, _, result, rfl⟩ := failAppend_result taken
  have eq := Message.append.inj (Option.some.inj (same.symm.trans queued))
  subst packet
  simp only [Cluster.update, ite_true]
  cases disk with
  | unchanged =>
    simp [Node.afterFailedAppend] at result
    rw [← result.2]
    exact ⟨rfl, rfl⟩
  | termAndVote =>
    simp [Node.afterFailedAppend] at result
    rw [← result.2]
    exact ⟨rfl, rfl⟩
  | cut kept =>
    obtain ⟨_, rfl⟩ := failed_cut result
    exact ⟨rfl, rfl⟩
  | suffix written =>
    obtain ⟨_, _, rfl⟩ := failed_suffix result
    exact ⟨rfl, rfl⟩

/-- A write failure that leaves the disk alone is a crash before delivery. -/
theorem failed_append_unchanged_refines {voters cluster after slot}
    (taken : failAppend cluster slot .unchanged = some after) : Continues voters cluster after := by
  obtain ⟨append, _, _, _, result, rfl⟩ := failAppend_result taken
  simp [Node.afterFailedAppend] at result
  rw [← result.2]
  exact .next .here (.crash append.recipient) rfl

/-- When the log did not match, a surviving term write is the ordinary
rejection followed by a crash. Neither step publishes a positive reply. -/
theorem failed_rejected_append_refines {voters cluster after slot append}
    (queued : cluster.network[slot]? = some (.append append))
    (rejected : ((cluster.nodes append.recipient).planReceive append).2 = none)
    (taken : failAppend cluster slot .termAndVote = some after) : Continues voters cluster after := by
  obtain ⟨packet, _, same, online, result, rfl⟩ := failAppend_result taken
  have eq := Message.append.inj (Option.some.inj (same.symm.trans queued))
  subst packet
  simp [Node.afterFailedAppend] at result
  rw [← result.2]
  have delivered : step voters cluster (.append slot) = some (cluster.handleAppend append) := by
    simp [step, queued, online]
  apply Continues.next (Continues.next .here (.append slot) delivered) (.crash append.recipient)
  have tip := stepAppend_rejected_keeps_tip (cluster.nodes append.recipient).hard append.term
    ((cluster.nodes append.recipient).log.mapEntries Entry.term) (append.request.mapEntries Entry.term) rejected
  simp [step, Cluster.handleAppend, Cluster.update, Node.receiveAppend, Node.afterCrash, rejected]
  funext id
  by_cases same : id = append.recipient
  · simp [same, Node.planReceive]
    generalize stepAppend (cluster.nodes append.recipient).hard append.term
      ((cluster.nodes append.recipient).log.mapEntries Entry.term) (append.request.mapEntries Entry.term) = plan at tip ⊢
    obtain ⟨⟨term, vote, logTerm, logIndex⟩, edit⟩ := plan
    simpa using tip
  · simp [same]

private theorem stop_accepted_append {voters : List Peer} {cluster : Cluster} {slot : Nat} {append : Append}
    {edit : AppendEdit} (queued : cluster.network[slot]? = some (.append append)) (online : (cluster.nodes append.recipient).online = true)
    (planned : ((cluster.nodes append.recipient).planReceive append).2 = some edit) :
    Continues voters cluster (cluster.update append.recipient ((cluster.nodes append.recipient).receiveAppend append).afterCrash) := by
  let delivered := cluster.handleAppend append
  have accepted : step voters cluster (.append slot) = some delivered := by
    simp [step, queued, online, delivered]
  let dropped := { delivered with network := cluster.network }
  have lost : step voters delivered (.drop 0) = some dropped := by
    simp [step, delivered, dropped, Cluster.handleAppend, Cluster.update, planned]
  apply Continues.next (Continues.next (Continues.next .here (.append slot) accepted) (.drop 0) lost)
    (.crash append.recipient)
  simp [step, delivered, dropped, Cluster.handleAppend, Cluster.update]
  funext id
  by_cases same : id = append.recipient <;> simp [same]

/-- Every replacement record can survive even when the write returns an
error. In that case the cluster can take the ordinary append step, drop
its acknowledgment, and crash the receiver. An edit with fewer surviving
records needs a different step. -/
theorem failed_full_append_refines {voters cluster after slot append written edit} (reached : Reached voters cluster)
    (queued : cluster.network[slot]? = some (.append append))
    (planned : ((cluster.nodes append.recipient).planReceive append).2 = some edit)
    (complete : written = (append.request.entries.drop edit.log.skip).length)
    (taken : failAppend cluster slot (.suffix written) = some after) : Continues voters cluster after := by
  obtain ⟨packet, stopped, same, online, result, rfl⟩ := failAppend_result taken

  -- Identify the interrupted packet by its slot in the network. Now the failure and the
  -- queued message refer to the same append.
  have eq := Message.append.inj (Option.some.inj (same.symm.trans queued))
  subst packet
  obtain ⟨actual, chosen, rfl⟩ := failed_suffix result
  have eq := Option.some.inj (chosen.symm.trans planned)
  subst actual
  subst written

  have delivered := append_delivered reached queued online
  have tip : ((cluster.nodes append.recipient).receiveAppend append).HasDiskTip := by
    simpa [Cluster.handleAppend, Cluster.update] using disk_tip delivered append.recipient
  rw [interruptedEdit_full planned tip]
  exact stop_accepted_append queued online planned

private theorem matchedAppend_keeps_log {node : Node} {append : Append} {edit : AppendEdit}
    (planned : (node.planReceive append).2 = some edit) (matched : edit.log.skip = append.request.entries.length) :
    let next := node.receiveAppend append
    next.entries = node.entries ∧
      next.hard.lastLogTerm = node.hard.lastLogTerm ∧ next.hard.lastLogIndex = node.hard.lastLogIndex := by
  have counts := planAppend_log_counts Entry.term node.log append.request edit (node.planReceive_edit planned)
  have keeps : edit.log.keep = node.entries.length := counts.2.2.1 matched
  refine ⟨by simp [Node.receiveAppend, planned, LogEdit.apply, keeps, matched], ?_⟩

  have current := stepAppend_accepts_current_term _ _ _ _ _ planned
  have accepted := (stepAppend_edit_of_current_term _ _ _ _ current).symm.trans planned
  simp only [Node.receiveAppend, Node.planReceive, stepAppend, UInt64.not_lt.mpr current, ite_false, accepted]
  simp [AppendRequest.mapEntries, matched]

/-- A heartbeat or an already matching batch needs no suffix write. If
the term write fails and survives, the disk matches an append whose
acknowledgment was lost before the receiver crashed. -/
theorem failed_matched_append_refines {voters cluster after slot append edit}
    (queued : cluster.network[slot]? = some (.append append))
    (planned : ((cluster.nodes append.recipient).planReceive append).2 = some edit)
    (matched : edit.log.skip = append.request.entries.length)
    (taken : failAppend cluster slot .termAndVote = some after) : Continues voters cluster after := by
  obtain ⟨packet, stopped, same, online, result, rfl⟩ := failAppend_result taken
  have eq := Message.append.inj (Option.some.inj (same.symm.trans queued))
  subst packet
  simp [Node.afterFailedAppend] at result
  rw [← result.2]
  let node := cluster.nodes append.recipient
  let complete := node.receiveAppend append
  obtain ⟨entries, term, index⟩ := matchedAppend_keeps_log planned matched
  let hard := { node.hard with term := complete.hard.term, votedFor := complete.hard.votedFor }
  have stopped : { node.afterCrash with hard } = complete.afterCrash := by
    change { node.afterCrash with entries := node.entries, hard := { complete.hard with
      lastLogTerm := node.hard.lastLogTerm
      lastLogIndex := node.hard.lastLogIndex } } = complete.afterCrash
    rw [← entries, ← term, ← index]
    rfl
  change Continues voters cluster (cluster.update append.recipient { node.afterCrash with hard })
  rw [stopped]
  exact stop_accepted_append queued online planned

end QuorumKit.Raft.History
