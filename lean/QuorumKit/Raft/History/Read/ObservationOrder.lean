import QuorumKit.Raft.History.Application.StateMachineSafety

/-!
# Ordering application observations

The recorded commit sequence can grow as packets arrive, including after
restart. A proposal made after invocation cannot already appear in that
sequence at invocation. Its term and index identify it. Once the host has
applied that entry, the observed applied index is past the commit length
at invocation. This applies to a write or to a no-op that marks a read.
-/

namespace QuorumKit.Raft.History

private theorem StorageContinues.keeps_commits {voters before after}
    (later : StorageContinues voters before after) : before.commits ⊆ after.commits := by
  induction later with
  | here => exact List.Subset.refl _
  | next _ _ taken ih => exact fun _ member => step_preserves_commit_history (step_facts taken) (ih member)
  | appendFailure _ _ _ taken ih =>
    obtain ⟨_, _, _, _, _, same⟩ := failAppend_result taken
    rw [same]
    exact ih

/-- A later recorded commit never changes a prefix already committed. -/
theorem StorageContinues.committed_entries_grow {voters before after} (later : StorageContinues voters before after)
    (reached : StorageReached voters before) : committedEntries before.commits <+: committedEntries after.commits :=
  (later.reached reached).committedEntries_extend later.keeps_commits

/-- A proposal made after invocation can commit only past the prefix
committed at invocation. The term and offset identify the proposal even
when commands repeat. -/
theorem StorageContinues.new_proposal_after_invocation {voters invocation response}
    (later : StorageContinues voters invocation response) (atInvocation : StorageReached voters invocation)
    {write : Proposal} (fresh : write ∉ invocation.proposals) (wrote : write ∈ response.proposals)
    {entry : Entry} (term : entry.term = write.entry.term)
    (present : (committedEntries response.commits)[write.prior.length]? = some entry) :
    (committedEntries invocation.commits).length ≤ write.prior.length := by
  apply Nat.le_of_not_gt
  intro tooEarly
  obtain ⟨_, same⟩ := later.committed_entries_grow atInvocation
  rw [← same, List.getElem?_append_left tooEarly] at present
  obtain ⟨proposal, member, offset, command⟩ := atInvocation.committed_entry_was_proposed present
  have equal := (later.reached atInvocation).proposals_same_term_index proposal write
    (later.proposal_stays_in_history member) wrote ((congrArg Entry.term command).trans term) offset
  exact fresh (equal ▸ member)

/-- The entry already applied at an offset also occurs at that offset in
the cluster's committed sequence. -/
theorem Application.Reached.applied_entry_is_committed {voters app}
    (reached : Application.Reached voters app) {peer : Peer} {offset : Nat} {entry : Entry}
    (applied : (app.appliedEntries peer)[offset]? = some entry) :
    (committedEntries app.cluster.commits)[offset]? = some entry := by
  have inside := (List.getElem?_eq_some_iff.mp applied).choose
  obtain ⟨_, same⟩ := reached.applied_prefix peer
  rwa [← same, List.getElem?_append_left inside]

/-- An observation through a new proposal is past the commit length at
invocation. Its applied index can also cover later concurrent commands. -/
theorem Application.Reached.observation_after_invocation {voters invocation response}
    (atInvocation : StorageReached voters invocation) (atResponse : Application.Reached voters response)
    (later : StorageContinues voters invocation response.cluster) (peer : Peer)
    {write : Proposal} (fresh : write ∉ invocation.proposals) (wrote : write ∈ response.cluster.proposals)
    {entry : Entry} (term : entry.term = write.entry.term)
    (applied : (response.appliedEntries peer)[write.prior.length]? = some entry) :
    (committedEntries invocation.commits).length < response.applied peer := by
  -- Pick an entry that the caller observed. Its position in the applied log gives us a
  -- position to check in the commit history.
  have inside := (List.getElem?_eq_some_iff.mp applied).choose
  have present := atResponse.applied_entry_is_committed applied
  exact Nat.lt_of_le_of_lt (later.new_proposal_after_invocation atInvocation fresh wrote term present) inside

/-- An observation after another one uses a longer applied prefix if it
waits for a proposal made after its invocation. -/
theorem Application.Reached.observations_in_real_time {voters first invocation second}
    (observed : Application.Reached voters first) (responded : Application.Reached voters second)
    (before : StorageContinues voters first.cluster invocation)
    (after : StorageContinues voters invocation second.cluster) (reader nextReader : Peer)
    {write : Proposal} (fresh : write ∉ invocation.proposals) (wrote : write ∈ second.cluster.proposals)
    {entry : Entry} (term : entry.term = write.entry.term)
    (applied : (second.appliedEntries nextReader)[write.prior.length]? = some entry) :
    first.applied reader < second.applied nextReader := by
  have grows := before.committed_entries_grow observed.cluster_reached
  have fits := ((observed.applied_prefix reader).trans grows).length_le
  exact Nat.lt_of_le_of_lt fits (observation_after_invocation (before.reached observed.cluster_reached)
    responded after nextReader fresh wrote term applied)

end QuorumKit.Raft.History
