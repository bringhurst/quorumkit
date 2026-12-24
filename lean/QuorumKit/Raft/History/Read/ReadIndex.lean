import QuorumKit.Raft.History.Commit.CommitPoint
import QuorumKit.Raft.History.Read.ReadContacts

/-!
# The leader's read index

A leader that has committed in its term already covers all lower-term
commits. It also remembers its own commits in the live campaign. Once
fresh contacts rule out a higher-term winner at invocation, the commit
index at invocation covers every command committed by that point.
-/

namespace QuorumKit.Raft.History

private theorem StorageReached.commit_has_winner {voters cluster} (reached : StorageReached voters cluster)
    (record : CommitRecord) (member : record ∈ cluster.commits) :
    ∃ campaign ∈ cluster.winners, campaign.term = record.term ∧ campaign.candidate = record.leader := by
  obtain ⟨before, earlier, path, cert⟩ := reached.committed_prefix_has_quorum record member
  obtain ⟨campaign, active, won⟩ := cert.election
  obtain ⟨candidate, term, inHistory⟩ := earlier.active_campaign_identity record.leader campaign active
  exact ⟨campaign, path.winner_stays_in_history (inHistory won), term.trans cert.term, candidate⟩

/-- The index captured at invocation covers all prior commits when the
leader has committed in its term and no higher-term campaign has won. -/
theorem StorageReached.read_index_covers_invocation {voters cluster} (reached : StorageReached voters cluster)
    (leader : Peer) (campaign : Campaign) (active : (cluster.nodes leader).campaign = some campaign)
    (won : elected (.stable voters) campaign = true)
    (ready : ∃ record ∈ cluster.commits, record.term = campaign.term)
    (noHigher : ∀ prior ∈ cluster.winners, prior.term ≤ campaign.term) :
    (committedEntries cluster.commits).length ≤ (cluster.nodes leader).committed := by
  -- Identify the leader that owns the current campaign. A commit in this term must come
  -- from that leader.
  obtain ⟨identity, term, inHistory⟩ := reached.active_campaign_identity leader campaign active
  have sameTerm (record : CommitRecord) (member : record ∈ cluster.commits) (same : record.term = campaign.term) :
      record.entries.length ≤ (cluster.nodes leader).committed := by
    obtain ⟨writer, recorded, writerTerm, owns⟩ := reached.commit_has_winner record member
    have sameLeader : record.leader = leader := owns.symm.trans
      ((reached.election_safety writer campaign recorded (inHistory won) (writerTerm.trans same)).trans identity)
    have known := reached.recorded_index_le_live_commit record member
      (by rw [sameLeader, ← term, same]) ⟨campaign, sameLeader.symm ▸ active⟩
    obtain ⟨_, _, _, cert⟩ := reached.committed_prefix_has_quorum record member
    rw [sameLeader] at known
    rw [cert.chosen, List.length_take]
    exact Nat.le_trans (Nat.min_le_left _ _) known

  rcases committedEntries_source cluster.commits with empty | ⟨tip, member, sequence⟩
  · simp [empty]
  · rw [sequence]
    obtain ⟨writer, recorded, writerTerm, _⟩ := reached.commit_has_winner tip member
    have order : tip.term ≤ campaign.term := writerTerm ▸ noHigher writer recorded
    by_cases same : tip.term = campaign.term
    · exact sameTerm tip member same
    · obtain ⟨current, logged, currentTerm⟩ := ready
      have older : tip.term < current.term := currentTerm.symm ▸ UInt64.lt_of_le_of_ne order same
      exact Nat.le_trans (reached.commit_prefix_before_term member logged older).length_le
        (sameTerm current logged currentTerm)

/-- A read round starts with an elected leader that has committed in its
term. Each remote vote in the contact quorum comes from a new append. -/
def FreshReadRound (voters : List Peer) (arrived checked : Cluster) (leader : Peer) : Prop :=
  ∃ campaign contacts, (arrived.nodes leader).campaign = some campaign ∧ elected (.stable voters) campaign = true ∧
    (∃ record ∈ arrived.commits, record.term = campaign.term) ∧ hasQuorum (.stable voters) contacts = true ∧
    ∀ voter, contacts voter = true → voter = leader ∨ FreshAppendContact voters arrived checked leader voter campaign.term

/-- The commit index sampled when the round started is a sufficient floor
for a local read at any replica. -/
theorem FreshReadRound.covers_invocation {voters arrived checked leader}
    (round : FreshReadRound voters arrived checked leader) (reached : StorageReached voters arrived) :
    (committedEntries arrived.commits).length ≤ (arrived.nodes leader).committed := by
  obtain ⟨campaign, contacts, active, won, ready, quorum, fresh⟩ := round
  have term := (reached.active_campaign_identity leader campaign active).2.1.symm
  exact reached.read_index_covers_invocation leader campaign active won ready
    (reached.fresh_contacts_exclude_prior_winner term contacts quorum fresh)

/-- The leader already committed in this term, so this protocol never
serves a read at index zero. -/
theorem FreshReadRound.positive_index {voters arrived checked leader}
    (round : FreshReadRound voters arrived checked leader) (reached : StorageReached voters arrived) :
    0 < (arrived.nodes leader).committed := by
  have floor := round.covers_invocation reached
  obtain ⟨_, _, _, _, ⟨record, member, _⟩, _, _⟩ := round
  obtain ⟨_, _, _, cert⟩ := reached.committed_prefix_has_quorum record member
  obtain ⟨entry, current, _⟩ := cert.currentEntry
  have present := (List.getElem?_eq_some_iff.mp current).choose
  have nonempty : 0 < record.entries.length := by
    rw [cert.chosen, List.length_take]
    have positive := cert.positive
    omega
  exact Nat.lt_of_lt_of_le nonempty (Nat.le_trans (reached.commit_prefix_of_entries member).length_le floor)

/-- The caller can invoke the round at a follower and forward it to the
leader. The sampled index covers the follower's invocation because the
committed sequence only grows while the request is in flight. -/
theorem FreshReadRound.read_point_from_invocation {voters invocation arrived checked response leader}
    (round : FreshReadRound voters arrived checked leader) (atInvocation : StorageReached voters invocation)
    (atResponse : Application.Reached voters response) (forward : StorageContinues voters invocation arrived)
    (confirm : StorageContinues voters arrived checked) (serve : StorageContinues voters checked response.cluster)
    (peer : Peer) (applied : (arrived.nodes leader).committed ≤ response.applied peer) (initial : α) (run : α → Entry → α) :
    ∃ point, ReadPoint voters invocation point response.cluster (response.applied peer) ∧
      response.machineState peer initial run =
        ((committedEntries point.commits).take (response.applied peer)).foldl run initial := by
  have arrivedAfter := (forward.committed_entries_grow atInvocation).length_le
  have covers := round.covers_invocation (forward.reached atInvocation)
  exact atResponse.read_point_after_floor atInvocation (forward.trans (confirm.trans serve)) peer _
    (Nat.le_trans arrivedAfter covers) applied initial run

/-- After the quorum check, the serving replica can return its state once
it has applied through the sampled index. The observed value agrees with
the committed sequence at a point in the caller's interval. -/
theorem FreshReadRound.read_point {voters arrived checked response leader}
    (round : FreshReadRound voters arrived checked leader) (atInvocation : StorageReached voters arrived)
    (atResponse : Application.Reached voters response) (confirm : StorageContinues voters arrived checked)
    (serve : StorageContinues voters checked response.cluster) (peer : Peer)
    (applied : (arrived.nodes leader).committed ≤ response.applied peer) (initial : α) (run : α → Entry → α) :
    ∃ point, ReadPoint voters arrived point response.cluster (response.applied peer) ∧
      response.machineState peer initial run =
        ((committedEntries point.commits).take (response.applied peer)).foldl run initial :=
  round.read_point_from_invocation atInvocation atResponse .here confirm serve peer applied initial run

end QuorumKit.Raft.History
