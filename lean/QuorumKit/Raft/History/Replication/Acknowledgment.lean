import QuorumKit.Raft.History.Log.Provenance
import QuorumKit.Raft.History.Replication.AppendSource

/-!
# Acknowledgments and durable matches

A leader needs to know which replicas made the same writes.
The reply to an accepted append identifies the request and the last
index it covered. It records a match at the moment of the write. An
older reply can arrive after the follower has restarted or changed
terms, so it cannot certify what is on disk at delivery time.
-/

namespace QuorumKit.Raft.History

private theorem acknowledgment_step {voters before after} (facts : StepFacts voters before after)
    {append : Append} (queued : Message.acknowledged append ∈ after.network) :
    Message.acknowledged append ∈ before.network ∨
      (after = before.handleAppend append ∧ Message.append append ∈ before.network ∧
        ∃ edit, ((before.nodes append.recipient).planReceive append).2 = some edit) := by
  cases facts with
  | start _ _ _ _ =>
    rcases List.mem_append.mp queued with new | old
    · obtain ⟨_, _, eq⟩ := List.mem_map.mp new
      cases eq
    · exact Or.inl old
  | vote _ _ _ =>
    left
    unfold Cluster.handleRequest at queued
    dsimp only at queued
    split at queued <;> simpa [Cluster.sendGrant, Cluster.update] using queued
  | send _ _ _ _ _ _ _ _ _ => exact Or.inl (by simpa using queued)
  | receive request sent =>
    cases planned : ((before.nodes request.recipient).planReceive request).2 with
    | none => exact Or.inl (by simpa [Cluster.handleAppend, planned] using queued)
    | some edit =>
      simp [Cluster.handleAppend, planned] at queued
      rcases queued with rfl | old
      · exact Or.inr ⟨rfl, sent, edit, planned⟩
      · exact Or.inl old
  | drop slot => exact Or.inl ((List.eraseIdx_sublist before.network slot).subset queued)
  | grant _ _ _ _ _ | propose _ _ _ _ | matchReply _ _ _ | commit _ _ _ _ | crash _ | restart _ | unchanged =>
    exact Or.inl queued

/-- A positive reply in flight came from a step that accepted the request
and wrote the log. The write state lies on the same history as the reply.
Together with `accepted_append_covers_prefix`, this identifies the exact
commands on disk through the acknowledged index at that time. -/
theorem acknowledgment_follows_write {voters cluster} (reached : Reached voters cluster)
    (append : Append) (queued : Message.acknowledged append ∈ cluster.network) :
    ∃ before, Reached voters before ∧ Continues voters before cluster ∧
      Reached voters (before.handleAppend append) ∧ Continues voters (before.handleAppend append) cluster ∧
      ((before.handleAppend append).nodes append.recipient).hard.term = append.term ∧
      Message.append append ∈ before.network ∧
      ∃ edit, ((before.nodes append.recipient).planReceive append).2 = some edit := by
  induction reached with
  | initial => simp at queued
  | next prior action taken ih =>
    rcases acknowledgment_step (step_facts taken) queued with old | new
    · obtain ⟨before, reached, later, written, sinceWrite, term, sent, accepted⟩ := ih old
      exact ⟨before, reached, .next later action taken, written, .next sinceWrite action taken, term, sent, accepted⟩
    · obtain ⟨rfl, sent, accepted⟩ := new
      obtain ⟨edit, planned⟩ := accepted
      have term := Node.receiveAppend_accepted_term planned
      exact ⟨_, prior, .next .here action taken, .next prior action taken, .here,
        by simpa [Cluster.handleAppend, Cluster.update] using term, sent, edit, planned⟩

theorem StorageReached.acknowledgment_follows_write {voters cluster} (reached : StorageReached voters cluster)
    (append : Append) (queued : Message.acknowledged append ∈ cluster.network) :
    ∃ before, StorageReached voters before ∧ StorageContinues voters before cluster ∧
      StorageReached voters (before.handleAppend append) ∧ StorageContinues voters (before.handleAppend append) cluster ∧
      ((before.handleAppend append).nodes append.recipient).hard.term = append.term ∧
      Message.append append ∈ before.network ∧
      ∃ edit, ((before.nodes append.recipient).planReceive append).2 = some edit := by
  induction reached with
  | initial => simp at queued
  | next prior action taken ih =>
    rcases acknowledgment_step (step_facts taken) queued with old | new
    · obtain ⟨before, reached, later, written, sinceWrite, term, sent, accepted⟩ := ih old
      exact ⟨before, reached, .next later action taken, written, .next sinceWrite action taken, term, sent, accepted⟩
    · obtain ⟨rfl, sent, edit, planned⟩ := new
      have term := Node.receiveAppend_accepted_term planned
      exact ⟨_, prior, .next .here action taken, .next prior action taken, .here,
        by simpa [Cluster.handleAppend, Cluster.update] using term, sent, edit, planned⟩
  | appendFailure _ slot disk taken ih =>
    obtain ⟨_, _, _, _, _, rfl⟩ := failAppend_result taken
    obtain ⟨before, reached, later, written, sinceWrite, term, sent, accepted⟩ := ih queued
    exact ⟨before, reached, .appendFailure later slot disk taken, written, .appendFailure sinceWrite slot disk taken,
      term, sent, accepted⟩

/-- A queued reply from the live term shows that this voter wrote the
leader's current prefix through the reply's index.
The witness describes the voter when it accepted the append. It makes
no claim about what the voter has on disk at delivery. -/
theorem acknowledgment_matches_live_leader {voters cluster} (reached : Reached voters cluster)
    (append : Append) (queued : Message.acknowledged append ∈ cluster.network)
    (sameTerm : (cluster.nodes append.sender).hard.term = append.term)
    (active : (cluster.nodes append.sender).campaign.isSome = true) :
    append.through ≤ (cluster.nodes append.sender).entries.length ∧
      ∃ written, Reached voters written ∧ Continues voters written cluster ∧
        (written.nodes append.recipient).hard.term = append.term ∧
        (written.nodes append.recipient).entries.take append.through =
          (cluster.nodes append.sender).entries.take append.through := by
  -- Find the step where the follower wrote the batch. The leader may have added more
  -- entries while the acknowledgment was in flight.
  obtain ⟨before, prior, later, written, sinceWrite, term, sent, _, planned⟩ :=
    acknowledgment_follows_write reached append queued
  obtain ⟨source, fromBefore, fromNow, boundary, batch⟩ := live_sender_extends_sent_log prior later append sent sameTerm active
  obtain ⟨fits, covered⟩ := accepted_append_matches_source prior fromBefore boundary batch planned
  refine ⟨Nat.le_trans fits fromNow.length_le, _, written, sinceWrite, term, ?_⟩
  obtain ⟨suffix, extended⟩ := fromNow
  rw [← extended, List.take_append_of_le_length fits]
  exact covered.symm

/-- Interrupted appends leave old replies in flight. A live leader
counts such a reply only for a prefix it still has in the same term. -/
theorem StorageReached.acknowledgment_matches_live_leader {voters cluster} (reached : StorageReached voters cluster)
    (append : Append) (queued : Message.acknowledged append ∈ cluster.network)
    (sameTerm : (cluster.nodes append.sender).hard.term = append.term)
    (active : (cluster.nodes append.sender).campaign.isSome = true) :
    append.through ≤ (cluster.nodes append.sender).entries.length ∧
      ∃ written, StorageReached voters written ∧ StorageContinues voters written cluster ∧
        (written.nodes append.recipient).hard.term = append.term ∧
        (written.nodes append.recipient).entries.take append.through =
          (cluster.nodes append.sender).entries.take append.through := by
  obtain ⟨before, prior, later, written, sinceWrite, term, sent, _, planned⟩ :=
    reached.acknowledgment_follows_write append queued
  obtain ⟨source, fromBefore, fromNow, boundary, batch⟩ :=
    prior.live_sender_extends_sent_log later append sent sameTerm active
  obtain ⟨fits, covered⟩ := prior.accepted_append_matches_source fromBefore boundary batch planned
  refine ⟨Nat.le_trans fits fromNow.length_le, _, written, sinceWrite, term, ?_⟩
  obtain ⟨suffix, extended⟩ := fromNow
  rw [← extended, List.take_append_of_le_length fits]
  exact covered.symm

end QuorumKit.Raft.History
