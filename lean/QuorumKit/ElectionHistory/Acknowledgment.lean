import QuorumKit.ElectionHistory.Provenance

/-!
# Acknowledgments and durable matches

A leader needs evidence that other replicas have made the same writes.
The reply to an accepted append identifies the request and the last
index it covered. It records a match at the moment of the write. An
older reply can arrive after the follower has restarted or changed
terms, so it cannot certify what is on disk at delivery time.
-/

namespace QuorumKit.ElectionHistory

/-- The steps of one history after an earlier state. Use this to relate
an acknowledgment to the write that preceded it, even after a crash. -/
inductive Continues (voters : List Peer) (earlier : Cluster) : Cluster → Prop where
  | here : Continues voters earlier earlier
  | next {before after : Cluster} (prior : Continues voters earlier before) (action : Action)
      (taken : step voters before action = some after) : Continues voters earlier after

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
  | grant _ _ _ _ _ | propose _ _ _ _ | crash _ | restart _ | unchanged => exact Or.inl queued

/-- A positive reply in flight came from a step that accepted the request
and wrote the log. The write state lies on the same history as the reply.
Together with `accepted_append_covers_prefix`, this identifies the exact
commands on disk through the acknowledged index at that time. -/
theorem acknowledgment_follows_write {voters cluster} (reached : Reached voters cluster)
    (append : Append) (queued : Message.acknowledged append ∈ cluster.network) :
    ∃ before, Reached voters before ∧ Continues voters (before.handleAppend append) cluster ∧
      ((before.handleAppend append).nodes append.recipient).hard.term = append.term ∧
      Message.append append ∈ before.network ∧
      ∃ edit, ((before.nodes append.recipient).planReceive append).2 = some edit := by
  induction reached with
  | initial => simp at queued
  | next prior action taken ih =>
    rcases acknowledgment_step (step_facts taken) queued with old | new
    · obtain ⟨before, reached, later, sent, accepted⟩ := ih old
      exact ⟨before, reached, .next later action taken, sent, accepted⟩
    · obtain ⟨rfl, sent, accepted⟩ := new
      obtain ⟨edit, planned⟩ := accepted
      have term := Node.receiveAppend_accepted_term planned
      exact ⟨_, prior, .here, by simpa [Cluster.handleAppend, Cluster.update] using term, sent, edit, planned⟩

end QuorumKit.ElectionHistory
