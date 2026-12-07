import QuorumKit.ElectionHistory.Model

/-!
# Command writes in the cluster model

An election compares log tips. Replication copies the commands at those
positions. The two views must agree on which entries a follower keeps.
The term view lets the native driver plan a disk edit without copying the
commands into Lean. The command view lets a cluster proof name the
entries that survive the edit.
-/

namespace QuorumKit.ElectionHistory

/-- A leader adds exactly one command in its current term. Writing that
command leaves the leader's vote and campaign in place. -/
theorem Node.propose_writes_command {node next : Node} {voters : List Peer} {command : Nat}
    (written : node.propose voters command = some next) :
    next.entries = node.entries ++ [⟨node.hard.term, command⟩] ∧
      next.hard.term = node.hard.term ∧ next.hard.votedFor = node.hard.votedFor ∧
      next.campaign = node.campaign := by
  cases active : node.campaign with
  | none => simp [Node.propose, active] at written
  | some campaign =>
    by_cases won : elected (.stable voters) campaign = true
    · let replica : ReplicaState := { hard := node.hard, role := .leader (.stable voters) campaign won }
      simp [Node.propose, active, won] at written
      change (appendLocal replica maxTerm).bind _ = some next at written
      cases assigned : appendLocal replica maxTerm with
      | none => simp [assigned] at written
      | some updated =>
        have ⟨_, _, term, vote, _⟩ := appendLocal_extends replica updated maxTerm assigned
        simp [assigned] at written
        subst next
        exact ⟨rfl, term, vote, rfl⟩
    · simp [Node.propose, active, won] at written

/-- An append can advance the term without granting a vote. In the same
term, the old vote stays on disk. These are the two facts the election
history needs when an append arrives between two vote requests. -/
theorem Node.receiveAppend_preserves_vote (node : Node) (append : Append) :
    node.hard.term ≤ (node.receiveAppend append).hard.term ∧
      ((node.receiveAppend append).hard.term = node.hard.term →
        (node.receiveAppend append).hard.votedFor = node.hard.votedFor) := by
  exact ⟨stepAppend_term_monotone .., fun same => stepAppend_preserves_vote_in_term _ _ _ _ same⟩

/-- Receiving an append either keeps the old campaign for a stale message
or clears it because a leader has contacted this replica. -/
theorem Node.receiveAppend_campaign (node : Node) (append : Append) (c : Campaign)
    (active : (node.receiveAppend append).campaign = some c) : node.campaign = some c := by
  by_cases stale : append.term < node.hard.term
  · simpa [Node.receiveAppend, stale] using active
  · simp [Node.receiveAppend, stale] at active

/-- If the follower accepts a request, the commands on disk agree with
applying the reference merge to the old log and the delivered request.
This relates the representation of the edit to whole entries. Showing
that matching terms imply matching commands needs a cluster invariant. -/
theorem Node.receiveAppend_merges_entries {node : Node} {append : Append} {edit : AppendEdit}
    (accepted : (node.planReceive append).2 = some edit) :
    appendLog Entry.term node.log append.request = some
      { node.log with entries := (node.receiveAppend append).entries, committed := edit.committed } := by
  have current := stepAppend_accepts_current_term _ _ _ _ _ accepted
  have planned : planAppend Entry.term node.log append.request = some edit := by
    rw [← planAppend_map_terms]
    exact (stepAppend_edit_of_current_term _ _ _ _ current).symm.trans accepted

  -- Decode the same edit over command entries and use the merge theorem.
  rw [← planAppend_applies, planned]
  simp [Node.receiveAppend, accepted, Node.log]

end QuorumKit.ElectionHistory
