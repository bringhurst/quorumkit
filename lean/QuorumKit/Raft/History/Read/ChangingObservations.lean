import QuorumKit.Raft.History.Commit.CommitAgreement
import QuorumKit.Raft.History.Application.ChangingApplication
import QuorumKit.Raft.History.Read.ChangingReads

/-!
# Observations with changing voters

A reply uses a prefix of the longest commit, including after a replay.
The fresh round covers every commit at arrival. A forwarded read starts
at the caller, before the request reaches the leader.
-/

namespace QuorumKit.Raft.History.Changing

theorem Reached.commit_prefix_of_entries {rules : Rules} {run : Run} (reached : Reached rules run)
    {record : CommitRecord} (member : record ∈ run.cluster.commits) :
    record.entries <+: committedEntries run.cluster.commits := by
  have length := committedEntries_length member
  rcases committedEntries_source run.cluster.commits with empty | ⟨source, logged, same⟩
  · rw [empty] at length ⊢
    have nil : record.entries = [] := List.length_eq_zero_iff.mp (by simpa using length)
    simp [nil]
  · rw [same] at length ⊢
    rcases reached.commit_prefixes_compare member logged with first | second
    · exact first
    · simpa only [second.eq_of_length_le length] using List.prefix_rfl (l := record.entries)

theorem Continues.committed_entries_grow {rules : Rules} {before after : Run}
    (path : Continues rules before after) (reached : Reached rules before) :
    committedEntries before.cluster.commits <+: committedEntries after.cluster.commits := by
  rcases committedEntries_source before.cluster.commits with empty | ⟨record, member, same⟩
  · simp [empty]
  · rw [same]
    exact (path.reached reached).commit_prefix_of_entries (path.keeps_commits member)

structure CommitPoint (rules : Rules) (invocation before after response : Run) (index : Nat) : Prop where
  incoming : Continues rules invocation before
  taken : ∃ event, step rules before event = some after
  outgoing : Continues rules after response
  pending : (committedEntries before.cluster.commits).length < index
  covered : index ≤ (committedEntries after.cluster.commits).length

theorem Continues.first_commit_through {rules : Rules} {invocation response : Run}
    (path : Continues rules invocation response) {index : Nat}
    (pending : (committedEntries invocation.cluster.commits).length < index)
    (covered : index ≤ (committedEntries response.cluster.commits).length) :
    ∃ before after, CommitPoint rules invocation before after response index := by
  induction path with
  | here => omega
  | @next before after prior event taken ih =>
    by_cases earlier : index ≤ (committedEntries before.cluster.commits).length
    · obtain ⟨left, right, point⟩ := ih earlier
      exact ⟨left, right, { point with outgoing := .next point.outgoing event taken }⟩
    · exact ⟨before, after, prior, ⟨event, taken⟩, .here, Nat.lt_of_not_ge earlier, covered⟩

/-- The sampled cursor reads the same entries as the cluster's commit
history. The host has to read the state for this cursor as one view. -/
theorem AppliedRun.Reached.applied_prefix {rules : Rules} {app : AppliedRun} (reached : Reached rules app)
    (peer : Peer) (known : app.applied peer ≤ (app.run.cluster.nodes peer).committed) :
    (app.run.cluster.nodes peer).entries.take (app.applied peer) <+: committedEntries app.run.cluster.commits := by
  by_cases empty : app.applied peer = 0
  · simp [empty]
  obtain ⟨record, logged, fits, _⟩ := reached.capture_prefix peer (Nat.pos_of_ne_zero empty)
  rw [reached.consensus.known_commit_matches_record logged peer known fits]
  exact (List.take_prefix _ _).trans (reached.consensus.commit_prefix_of_entries logged)

/-- The commit record behind the last apply also fixes the length
of the prefix we can read from this disk. -/
theorem AppliedRun.Reached.applied_length {rules : Rules} {app : AppliedRun} (reached : Reached rules app)
    (peer : Peer) (known : app.applied peer ≤ (app.run.cluster.nodes peer).committed) :
    ((app.run.cluster.nodes peer).entries.take (app.applied peer)).length = app.applied peer := by
  by_cases empty : app.applied peer = 0
  · simp [empty]

  obtain ⟨record, logged, fits, _⟩ := reached.capture_prefix peer (Nat.pos_of_ne_zero empty)
  rw [reached.consensus.known_commit_matches_record logged peer known fits, List.length_take_of_le fits]

def ReadPoint (rules : Rules) (invocation point response : Run) (index : Nat) : Prop :=
  (point = invocation ∧ index = (committedEntries invocation.cluster.commits).length) ∨
    ∃ before, CommitPoint rules invocation before point response index

/-- With a floor covering the caller's invocation, use the invocation
point or the first commit through the observed cursor. -/
theorem AppliedRun.Reached.read_prefix_after_floor {rules : Rules} {invocation : Run} {response : AppliedRun}
    (atInvocation : Changing.Reached rules invocation) (atResponse : Reached rules response)
    (path : Continues rules invocation response.run) (peer : Peer)
    (covers : (committedEntries invocation.cluster.commits).length ≤ response.applied peer)
    (known : response.applied peer ≤ (response.run.cluster.nodes peer).committed) :
    ∃ point, ReadPoint rules invocation point response.run (response.applied peer) ∧
      (response.run.cluster.nodes peer).entries.take (response.applied peer) =
        (committedEntries point.cluster.commits).take (response.applied peer) := by
  have observed := atResponse.applied_prefix peer known
  have fits := atResponse.applied_length peer known

  have result {point : Run} (kept : committedEntries point.cluster.commits <+: committedEntries response.run.cluster.commits)
      (ready : response.applied peer ≤ (committedEntries point.cluster.commits).length) :
      (response.run.cluster.nodes peer).entries.take (response.applied peer) =
        (committedEntries point.cluster.commits).take (response.applied peer) := by
    have length : ((response.run.cluster.nodes peer).entries.take (response.applied peer)).length ≤
        (committedEntries point.cluster.commits).length := by simpa only [fits] using ready
    have same := List.prefix_iff_eq_take.mp (List.prefix_of_prefix_length_le observed kept length)
    simpa only [fits] using same

  rcases Nat.eq_or_lt_of_le covers with atStart | afterStart
  · exact ⟨invocation, Or.inl ⟨rfl, atStart.symm⟩,
      result (path.committed_entries_grow atInvocation) (Nat.le_of_eq atStart.symm)⟩
  · obtain ⟨before, after, point⟩ := path.first_commit_through afterStart (fits ▸ observed.length_le)

    -- Pin the observation to the step that first covered its index. Later commits extend
    -- the prefix we just found.
    obtain ⟨event, taken⟩ := point.taken
    have reached := Changing.Reached.next (point.incoming.reached atInvocation) event taken
    exact ⟨after, Or.inr ⟨before, point⟩, result (point.outgoing.committed_entries_grow reached) point.covered⟩

/-- Replay the application through the same prefix the caller read. -/
theorem AppliedRun.Reached.read_point_after_floor {rules : Rules} {invocation : Run} {response : AppliedRun}
    (atInvocation : Changing.Reached rules invocation) (atResponse : Reached rules response)
    (path : Continues rules invocation response.run) (peer : Peer)
    (covers : (committedEntries invocation.cluster.commits).length ≤ response.applied peer)
    (known : response.applied peer ≤ (response.run.cluster.nodes peer).committed) (initial : α) (apply : α → Entry → α) :
    ∃ point, ReadPoint rules invocation point response.run (response.applied peer) ∧
      ((response.run.cluster.nodes peer).entries.take (response.applied peer)).foldl apply initial =
        ((committedEntries point.cluster.commits).take (response.applied peer)).foldl apply initial := by
  obtain ⟨point, within, same⟩ := atResponse.read_prefix_after_floor atInvocation path peer covers known
  exact ⟨point, within, by rw [same]⟩

/-- A read covering every commit record covers the whole history so far. -/
theorem committedEntries_le {records : List CommitRecord} {index : Nat}
    (covers : ∀ record ∈ records, record.entries.length ≤ index) :
    (committedEntries records).length ≤ index := by
  rcases committedEntries_source records with empty | ⟨record, member, same⟩
  · simp [empty]
  · exact same ▸ covers record member

/-- Chase a forwarded read from the caller to the leader's fresh
round and back to the applied cursor. The caller must sample a value
from that cursor. The host implements restore and deterministic apply. -/
theorem AppliedRun.Reached.fresh_read_point {rules : Rules} {invocation arrived checked : Run} {response : AppliedRun}
    (atInvocation : Changing.Reached rules invocation) (atResponse : Reached rules response)
    (forward : Continues rules invocation arrived) (confirm : Continues rules arrived checked)
    (serve : Continues rules checked response.run) (leader : Peer) {campaign : Campaign}
    (active : (arrived.cluster.nodes leader).campaign = some campaign)
    (electedHere : elected (arrived.startingVoters leader) campaign = true)
    (ready : ∃ record ∈ arrived.cluster.commits, record.term = campaign.term)
    {fence : Nat} {sent : Peer → Nat → Append → Prop} (streams : Peer → AppendFlights)
    (contacts : ∀ peer, (streams peer).ContactsAfter fence (sent peer)
      (fun _ packet => FreshAppendTrace rules arrived checked leader peer campaign.term packet))
    (quorum : hasQuorum (rules.membership (arrived.cluster.nodes leader)).configuration
      (fun peer => decide (peer = leader ∨ fence < (streams peer).lastAck)) = true)
    (peer : Peer) (applied : (arrived.cluster.nodes leader).committed ≤ response.applied peer)
    (known : response.applied peer ≤ (response.run.cluster.nodes peer).committed) (initial : α) (apply : α → Entry → α) :
    ∃ point, ReadPoint rules invocation point response.run (response.applied peer) ∧
      ((response.run.cluster.nodes peer).entries.take (response.applied peer)).foldl apply initial =
        ((committedEntries point.cluster.commits).take (response.applied peer)).foldl apply initial := by
  have atArrival := forward.reached atInvocation
  have floor := atArrival.fresh_read_floor leader active electedHere ready streams contacts quorum
  have covers := committedEntries_le floor

  exact atResponse.read_point_after_floor atInvocation (forward.trans (confirm.trans serve)) peer
    (Nat.le_trans (forward.committed_entries_grow atInvocation).length_le (Nat.le_trans covers applied)) known initial apply

end QuorumKit.Raft.History.Changing
