import QuorumKit.Raft.History.Application.Model
import QuorumKit.Raft.History.Commit.CommitAgreement
import QuorumKit.Raft.History.Commit.CommitKnowledge

/-!
# Agreement at apply

Every command passed to apply is from a prefix the replica knows has
committed. Leader commits agree at each index, so that command is the
same at every replica and on each replay after restart. The applied
sequence is a prefix of the cluster's committed sequence. Replicas that
have applied through the same index compute the same deterministic state.
-/

namespace QuorumKit.Raft.History

/-- A Raft action runs the cluster step without adding an apply record.
Among Raft actions, only a crash clears the local applied sequence. -/
theorem Application.raft_step {voters before after action}
    (taken : Application.step voters before (.raft action) = some after) :
    History.step voters before.cluster action = some after.cluster ∧ after.history = before.history ∧
      after.appliedEntries = (match action with
        | .crash peer => before.resetEntries peer
        | _ => before.appliedEntries) := by
  cases raft : History.step voters before.cluster action with
  | none => simp [Application.step, raft] at taken
  | some cluster =>
    simp [Application.step, raft] at taken
    subst after
    refine ⟨rfl, rfl, ?_⟩
    cases action <;> rfl

theorem Application.failed_append_step {voters before after slot disk}
    (taken : Application.step voters before (.appendFailure slot disk) = some after) :
    failAppend before.cluster slot disk = some after.cluster ∧ after.history = before.history ∧
      after.cluster.commits = before.cluster.commits ∧
      ∃ peer, after.appliedEntries = before.resetEntries peer := by
  simp only [Application.step] at taken
  cases queued : before.cluster.network[slot]? with
  | none => simp [queued] at taken
  | some packet =>
    cases packet with
    | request _ _ | grant _ | acknowledged _ => simp [queued] at taken
    | append append =>
      cases failed : failAppend before.cluster slot disk with
      | none => simp [queued, failed] at taken
      | some cluster =>
        simp [queued, failed] at taken
        subst after
        obtain ⟨_, _, _, _, _, rfl⟩ := failAppend_result failed
        exact ⟨rfl, rfl, rfl, append.recipient, rfl⟩

theorem Application.apply_source {voters before after peer}
    (taken : Application.step voters before (.apply peer) = some after) :
    ∃ entry, before.applied peer < (before.cluster.nodes peer).committed ∧
      (before.cluster.nodes peer).entries[before.applied peer]? = some entry ∧
      after = before.recordApply peer entry := by
  simp only [Application.step] at taken
  split at taken
  · rename_i ready

    -- A successful apply needs room between the local cursor and the commit index. That gap
    -- gives us a committed source for this command.
    have fits : before.applied peer < (before.cluster.nodes peer).committed := by simpa using (Bool.and_eq_true_iff.mp ready).2
    cases present : (before.cluster.nodes peer).entries[before.applied peer]? with
    | none => simp [present] at taken
    | some entry =>
      simp [present] at taken
      exact ⟨entry, fits, rfl, taken.symm⟩
  · contradiction

/-- A successful application step is an ordinary cluster step, an
interrupted append, or a local apply with no change to the cluster. -/
theorem Application.step_cluster {voters before after action}
    (taken : Application.step voters before action = some after) :
    StorageContinues voters before.cluster after.cluster := by
  cases action with
  | raft action => exact .next .here action (Application.raft_step taken).1
  | appendFailure slot disk => exact .appendFailure .here slot disk (Application.failed_append_step taken).1
  | apply peer =>
    obtain ⟨_, _, _, rfl⟩ := Application.apply_source taken
    exact .here

/-- Applying commands does not run a consensus transition. The cluster
component of each application history is a reachable consensus state. -/
theorem Application.Reached.cluster_reached {voters app} (reached : Application.Reached voters app) :
    StorageReached voters app.cluster := by
  induction reached with
  | initial => exact .initial
  | next prior action taken ih =>
    cases action with
    | raft action => exact .next ih action (Application.raft_step taken).1
    | appendFailure slot disk => exact .appendFailure ih slot disk (Application.failed_append_step taken).1
    | apply peer =>
      obtain ⟨entry, _, _, rfl⟩ := Application.apply_source taken
      exact ih

/-- Each apply event names the command at the same index in a leader's
committed prefix. Later Raft and application steps keep that record. -/
theorem applied_command_was_committed {voters app} (reached : Application.Reached voters app)
    (applied : ApplyRecord) (member : applied ∈ app.history) :
    ∃ record ∈ app.cluster.commits, record.entries[applied.index - 1]? = some applied.entry := by
  induction reached with
  | initial => simp at member
  | @next before after prior action taken ih =>
    cases action with
    | raft action =>
      obtain ⟨raft, same, _⟩ := Application.raft_step taken
      obtain ⟨record, logged, atIndex⟩ := ih (same ▸ member)
      exact ⟨record, step_preserves_commit_history (step_facts raft) logged, atIndex⟩
    | appendFailure slot disk =>
      obtain ⟨_, same, commits, _⟩ := Application.failed_append_step taken
      obtain ⟨record, logged, atIndex⟩ := ih (same ▸ member)
      exact ⟨record, commits.symm ▸ logged, atIndex⟩
    | apply peer =>
      obtain ⟨entry, fits, present, rfl⟩ := Application.apply_source taken
      rcases List.mem_cons.mp member with rfl | older
      · obtain ⟨record, logged, length, covered⟩ := prior.cluster_reached.node_commit_has_prefix peer
          (Nat.lt_of_le_of_lt (Nat.zero_le _) fits)
        have commands := List.prefix_iff_eq_take.mp covered
        rw [List.length_take_of_le length] at commands
        have same := congrArg (fun log : List Entry => log[before.applied peer]?) commands
        exact ⟨record, logged, by simpa [List.getElem?_take, fits, present] using same⟩
      · exact ih older

/-- No two replicas apply different entries at the same log index.
This compares all apply events in the run, including replay after crash
and restart of the same replica. -/
theorem applied_commands_agree {voters app} (reached : Application.Reached voters app)
    (a b : ApplyRecord) (first : a ∈ app.history) (second : b ∈ app.history) (index : a.index = b.index) :
    a.entry = b.entry := by
  obtain ⟨recordA, loggedA, entryA⟩ := applied_command_was_committed reached a first
  obtain ⟨recordB, loggedB, entryB⟩ := applied_command_was_committed reached b second
  exact reached.cluster_reached.committed_commands_agree recordA recordB loggedA loggedB entryA (index.symm ▸ entryB)

private theorem reset_keeps_prefix {app : Application} {entries : List Entry}
    (applied : ∀ id, app.appliedEntries id <+: entries) (peer id : Peer) : app.resetEntries peer id <+: entries := by
  by_cases same : id = peer
  · simp [Application.resetEntries, same]
  · simpa [Application.resetEntries, same] using applied id

private theorem apply_extends_prefix {voters app} (reached : Application.Reached voters app)
    {peer : Peer} {entry : Entry} (prior : app.appliedEntries peer <+: committedEntries app.cluster.commits)
    (fits : app.applied peer < (app.cluster.nodes peer).committed)
    (present : (app.cluster.nodes peer).entries[app.applied peer]? = some entry) :
    app.appliedEntries peer ++ [entry] <+: committedEntries app.cluster.commits := by
  obtain ⟨record, logged, length, covered⟩ := reached.cluster_reached.node_commit_has_prefix peer (by omega)
  have recordPrefix := reached.cluster_reached.commit_prefix_of_entries logged
  let count := app.applied peer
  have written : record.entries.take (count + 1) <+: (app.cluster.nodes peer).entries :=
    (List.take_prefix_take_left fits).trans covered
  have committed : record.entries.take (count + 1) <+: committedEntries app.cluster.commits :=
    (List.take_prefix _ _).trans recordPrefix
  have size : (record.entries.take (count + 1)).length = count + 1 :=
    List.length_take_of_le (Nat.le_trans fits length)

  -- The replica has already applied the first count entries. Extend that prefix by the one
  -- entry it just read.
  have old : app.appliedEntries peer <+: record.entries.take (count + 1) :=
    List.prefix_of_prefix_length_le prior committed (by rw [size]; exact Nat.le_succ count)
  have next : (app.cluster.nodes peer).entries.take (count + 1) = app.appliedEntries peer ++ [entry] := by
    have same : (app.cluster.nodes peer).entries.take count = app.appliedEntries peer :=
      (List.prefix_iff_eq_take.mp (old.trans written)).symm
    rw [List.take_add_one, same, present]
    rfl
  rw [List.prefix_iff_eq_take.mp written, size, next] at committed
  exact committed

/-- Application consumes the committed sequence in order from index one.
A restart starts the same replay from the empty prefix. -/
theorem Application.Reached.applied_prefix {voters app} (reached : Application.Reached voters app) :
    ∀ peer, app.appliedEntries peer <+: committedEntries app.cluster.commits := by
  induction reached with
  | initial =>
    intro peer
    exact List.nil_prefix
  | @next before after prior action taken ih =>
    intro peer
    cases action with
    | raft action =>
      obtain ⟨raft, _, entries⟩ := Application.raft_step taken
      have grows := (StorageReached.next prior.cluster_reached action raft).committedEntries_extend
        (fun _ member => step_preserves_commit_history (step_facts raft) member)
      rw [entries]
      refine List.IsPrefix.trans ?_ grows
      cases action with
      | crash crashed => exact reset_keeps_prefix ih crashed peer
      | _ => exact ih peer
    | appendFailure slot disk =>
      obtain ⟨_, _, commits, crashed, entries⟩ := Application.failed_append_step taken
      rw [entries, commits]
      exact reset_keeps_prefix ih crashed peer
    | apply source =>
      obtain ⟨entry, fits, present, rfl⟩ := Application.apply_source taken
      by_cases same : peer = source
      · subst peer
        simpa [Application.recordApply] using apply_extends_prefix prior (ih source) fits present
      · simpa [Application.recordApply, same] using ih peer

/-- An application value is the deterministic result of running the
committed sequence through the replica's applied index. This says what
the value contains, without saying when a client can read it. -/
theorem Application.Reached.machineState_at_applied {voters app} (reached : Application.Reached voters app)
    (peer : Peer) (initial : α) (run : α → Entry → α) :
    app.machineState peer initial run = ((committedEntries app.cluster.commits).take (app.applied peer)).foldl run initial := by
  exact congrArg (fun entries : List Entry => entries.foldl run initial)
    (List.prefix_iff_eq_take.mp (reached.applied_prefix peer))

end QuorumKit.Raft.History
