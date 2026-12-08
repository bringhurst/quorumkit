import QuorumKit.ClusterHistory.Application
import QuorumKit.ClusterHistory.CommitAgreement
import QuorumKit.ClusterHistory.CommitKnowledge

/-!
# Agreement at apply

Every command passed to apply is from a prefix the replica knows has
committed. Leader commits agree at each index, so that command is the
same at every replica and on each replay after restart.
-/

namespace QuorumKit.ClusterHistory

private theorem Application.raft_step {voters before after action}
    (taken : Application.step voters before (.raft action) = some after) :
    ClusterHistory.step voters before.cluster action = some after.cluster ∧ after.history = before.history := by
  cases raft : ClusterHistory.step voters before.cluster action with
  | none => simp [Application.step, raft] at taken
  | some cluster =>
    simp [Application.step, raft] at taken
    subst after
    exact ⟨rfl, rfl⟩

private theorem Application.failed_append_step {voters before after slot disk}
    (taken : Application.step voters before (.appendFailure slot disk) = some after) :
    failAppend before.cluster slot disk = some after.cluster ∧ after.history = before.history ∧
      after.cluster.commits = before.cluster.commits := by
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
        exact ⟨rfl, rfl, rfl⟩

private theorem Application.apply_source {voters before after peer}
    (taken : Application.step voters before (.apply peer) = some after) :
    ∃ entry, before.applied peer < (before.cluster.nodes peer).committed ∧
      (before.cluster.nodes peer).entries[before.applied peer]? = some entry ∧
      after = before.recordApply peer entry := by
  simp only [Application.step] at taken
  split at taken
  · rename_i ready
    have fits : before.applied peer < (before.cluster.nodes peer).committed := by simpa using (Bool.and_eq_true_iff.mp ready).2
    cases present : (before.cluster.nodes peer).entries[before.applied peer]? with
    | none => simp [present] at taken
    | some entry =>
      simp [present] at taken
      exact ⟨entry, fits, rfl, taken.symm⟩
  · contradiction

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
      obtain ⟨raft, same⟩ := Application.raft_step taken
      obtain ⟨record, logged, atIndex⟩ := ih (same ▸ member)
      exact ⟨record, step_preserves_commit_history (step_facts raft) logged, atIndex⟩
    | appendFailure slot disk =>
      obtain ⟨_, same, commits⟩ := Application.failed_append_step taken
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

end QuorumKit.ClusterHistory
