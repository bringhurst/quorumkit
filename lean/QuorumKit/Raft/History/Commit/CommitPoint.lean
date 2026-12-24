import QuorumKit.Raft.History.Read.ObservationOrder

/-!
# When an index first commits

A leader can commit several entries in one step. For each of those entries,
the committed sequence is too short before the step and includes that entry
after it. Crashes, failed writes, and late records of shorter commits leave
that sequence in place. A reader can use this crossing to locate the value
it observed within the interval between invocation and response.
-/

namespace QuorumKit.Raft.History

structure CommitPoint (voters : List Peer) (invocation before after response : Cluster) (index : Nat) : Prop where
  incoming : StorageContinues voters invocation before
  taken : ∃ action, step voters before action = some after
  outgoing : StorageContinues voters after response
  pending : (committedEntries before.commits).length < index
  covered : index ≤ (committedEntries after.commits).length

/-- Find the step in the given history where the committed sequence first
includes `index`. The steps before it keep the sequence shorter. -/
theorem StorageContinues.first_commit_through {voters invocation response}
    (path : StorageContinues voters invocation response) {index : Nat}
    (pending : (committedEntries invocation.commits).length < index)
    (covered : index ≤ (committedEntries response.commits).length) :
    ∃ before after, CommitPoint voters invocation before after response index := by
  induction path with
  | here => omega
  | @next before after prior action taken ih =>
    -- Walk back one step. If the prefix already covered this index, its first commit lies
    -- farther back.
    by_cases earlier : index ≤ (committedEntries before.commits).length
    · obtain ⟨left, right, point⟩ := ih earlier
      exact ⟨left, right, { point with outgoing := .next point.outgoing action taken }⟩
    · exact ⟨before, after, prior, ⟨action, taken⟩, .here, Nat.lt_of_not_ge earlier, covered⟩
  | @appendFailure before after prior slot disk taken ih =>
    obtain ⟨_, _, _, _, _, rfl⟩ := failAppend_result taken
    obtain ⟨left, right, point⟩ := ih covered
    exact ⟨left, right, { point with outgoing := .appendFailure point.outgoing slot disk taken }⟩

/-- Commit history grows only on a leader commit. The step at this point
records a prefix of that leader's log. -/
theorem CommitPoint.records_commit {voters invocation before after response index}
    (point : CommitPoint voters invocation before after response index) :
    ∃ leader committed, (before.nodes leader).planCommit voters leader = some committed ∧
      (before.nodes leader).committed < committed ∧ after = before.recordCommit leader committed := by
  obtain ⟨_, taken⟩ := point.taken
  have grew := Nat.lt_of_lt_of_le point.pending point.covered
  clear point
  cases step_facts taken <;> try exact False.elim (Nat.lt_irrefl _ grew)
  case vote voter request _ =>
    unfold Cluster.handleRequest at grew
    dsimp only at grew
    split at grew <;> exact False.elim (Nat.lt_irrefl _ grew)
  case commit leader committed planned advanced => exact ⟨leader, committed, planned, advanced, rfl⟩

/-- The prefix chosen at the commit point survives through the response. -/
theorem CommitPoint.entries_prefix {voters invocation before after response index}
    (point : CommitPoint voters invocation before after response index)
    (reached : StorageReached voters invocation) : committedEntries after.commits <+: committedEntries response.commits := by
  obtain ⟨action, taken⟩ := point.taken
  exact point.outgoing.committed_entries_grow (.next (point.incoming.reached reached) action taken)

/-- When a writer waits for apply, its proposal first commits in its
invocation interval. Matching the term at its offset identifies the
whole proposal. -/
theorem Application.Reached.write_commit_point {voters invocation response}
    (atInvocation : StorageReached voters invocation) (atResponse : Application.Reached voters response)
    (path : StorageContinues voters invocation response.cluster) (peer : Peer)
    {write : Proposal} (fresh : write ∉ invocation.proposals) (wrote : write ∈ response.cluster.proposals)
    {entry : Entry} (term : entry.term = write.entry.term)
    (applied : (response.appliedEntries peer)[write.prior.length]? = some entry) :
    ∃ before after, CommitPoint voters invocation before after response.cluster (write.prior.length + 1) ∧
      (committedEntries after.commits)[write.prior.length]? = some write.entry := by
  have present := atResponse.applied_entry_is_committed applied
  have pending := path.new_proposal_after_invocation atInvocation fresh wrote term present
  have fits := (List.getElem?_eq_some_iff.mp present).choose
  obtain ⟨before, after, point⟩ := path.first_commit_through (Nat.lt_succ_of_le pending) fits
  obtain ⟨proposal, member, offset, same⟩ := atResponse.cluster_reached.committed_entry_was_proposed present
  have original := atResponse.cluster_reached.proposals_same_term_index proposal write member wrote
    ((congrArg Entry.term same).trans term) offset
  rw [original] at same

  obtain ⟨_, longer⟩ := point.entries_prefix atInvocation
  rw [← longer, List.getElem?_append_left point.covered] at present
  exact ⟨before, after, point, same.symm ▸ present⟩

/-- The value from a read that waits for its proposal can be placed at
the commit step that first covers the observed applied index. The model
allows that index to include commands after the read's own no-op. -/
theorem Application.Reached.observation_commit_point {voters invocation response}
    (atInvocation : StorageReached voters invocation) (atResponse : Application.Reached voters response)
    (path : StorageContinues voters invocation response.cluster) (peer : Peer) (initial : α) (run : α → Entry → α)
    {write : Proposal} (fresh : write ∉ invocation.proposals) (wrote : write ∈ response.cluster.proposals)
    {entry : Entry} (term : entry.term = write.entry.term)
    (applied : (response.appliedEntries peer)[write.prior.length]? = some entry) :
    ∃ before after, CommitPoint voters invocation before after response.cluster (response.applied peer) ∧
      response.machineState peer initial run =
        ((committedEntries after.commits).take (response.applied peer)).foldl run initial := by
  have pending := observation_after_invocation atInvocation atResponse path peer fresh wrote term applied

  -- A replica has applied the entry by the time it responds. That gives us the far end of
  -- the interval to search.
  have taken := atResponse.applied_prefix peer
  obtain ⟨before, after, point⟩ := path.first_commit_through pending taken.length_le
  have fromCommit := List.prefix_of_prefix_length_le taken (point.entries_prefix atInvocation) point.covered
  exact ⟨before, after, point, congrArg (fun entries : List Entry => entries.foldl run initial)
    (List.prefix_iff_eq_take.mp fromCommit)⟩

/-- A read can use the prefix at invocation if no newer index is needed.
Otherwise use the first step that commits the observed index. -/
def ReadPoint (voters : List Peer) (invocation point response : Cluster) (index : Nat) : Prop :=
  (point = invocation ∧ index = (committedEntries invocation.commits).length) ∨
    ∃ before, CommitPoint voters invocation before point response index

/-- A replica can read locally once its applied prefix reaches a floor
that covers all commits at invocation. It can include later commands.
This does not establish that a leader chose a sufficient read floor. -/
theorem Application.Reached.read_point_after_floor {voters invocation response}
    (atInvocation : StorageReached voters invocation) (atResponse : Application.Reached voters response)
    (path : StorageContinues voters invocation response.cluster) (peer : Peer) (floor : Nat)
    (covers : (committedEntries invocation.commits).length ≤ floor) (applied : floor ≤ response.applied peer)
    (initial : α) (run : α → Entry → α) :
    ∃ point, ReadPoint voters invocation point response.cluster (response.applied peer) ∧
      response.machineState peer initial run =
        ((committedEntries point.commits).take (response.applied peer)).foldl run initial := by
  have taken := atResponse.applied_prefix peer
  have result {point : Cluster} (kept : committedEntries point.commits <+: committedEntries response.cluster.commits)
      (ready : response.applied peer ≤ (committedEntries point.commits).length) :
      response.machineState peer initial run =
        ((committedEntries point.commits).take (response.applied peer)).foldl run initial :=
    congrArg (fun entries : List Entry => entries.foldl run initial)
      (List.prefix_iff_eq_take.mp (List.prefix_of_prefix_length_le taken kept ready))
  rcases Nat.eq_or_lt_of_le (Nat.le_trans covers applied) with atStart | afterStart
  · exact ⟨invocation, Or.inl ⟨rfl, atStart.symm⟩, result (path.committed_entries_grow atInvocation) (Nat.le_of_eq atStart.symm)⟩
  · obtain ⟨before, after, point⟩ := path.first_commit_through afterStart taken.length_le
    exact ⟨after, Or.inr ⟨before, point⟩, result (point.entries_prefix atInvocation) point.covered⟩

end QuorumKit.Raft.History
