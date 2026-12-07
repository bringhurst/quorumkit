import QuorumKit.ClusterHistory.Log.WriteIndexes

/-!
# A completed campaign stops counting votes

Election safety identifies the candidate for a term. For this model the
full winning vote set is fixed as well. Winning stops vote counting, and
a crash or step-down ends the campaign. A candidate cannot replace that
campaign at the same term.
-/

namespace QuorumKit.ClusterHistory

/-- The candidate's term has reached the winning term. If it still has
an active campaign in that term, the votes are the ones it won with. -/
private def KeepsWinner (node : Node) (winner : Campaign) : Prop :=
  winner.term ≤ node.hard.term ∧ (node.hard.term = winner.term → ∀ c, node.campaign = some c → c = winner)

/-- A newly recorded win names the live campaign at the end of the step. -/
private theorem new_winner {voters before after} (facts : StepFacts voters before after)
    (reached : Reached voters after) {winner : Campaign} (member : winner ∈ after.winners) :
    winner ∈ before.winners ∨ ((after.nodes winner.candidate).campaign = some winner ∧
      (after.nodes winner.candidate).hard.term = winner.term) := by
  have identify (peer : Peer) (active : (after.nodes peer).campaign = some winner) :
      (after.nodes winner.candidate).campaign = some winner ∧ (after.nodes winner.candidate).hard.term = winner.term := by
    obtain ⟨owner, term, _⟩ := active_campaign_identity reached peer winner active
    simpa only [owner] using And.intro active term.symm
  cases facts <;> try exact Or.inl member
  case start peer hard campaign started =>
    simp only [Cluster.start, Cluster.saveCampaign, Cluster.update] at member
    split at member
    · rcases List.mem_cons.mp member with rfl | old
      · exact Or.inr (identify peer (by simp [Cluster.start, Cluster.saveCampaign, Cluster.update]))
      · exact Or.inl old
    · exact Or.inl member
  case grant grant campaign queued active pending =>
    simp only [Cluster.countGrant, Cluster.saveCampaign, Cluster.update] at member
    split at member
    · rcases List.mem_cons.mp member with rfl | old
      · exact Or.inr (identify grant.candidate (by simp [Cluster.countGrant, Cluster.saveCampaign, Cluster.update]))
      · exact Or.inl old
    · exact Or.inl member
  case vote peer request _ =>
    left
    unfold Cluster.handleRequest at member
    dsimp only at member
    split at member <;> exact member

private theorem keep_old_winner {voters before after action winner}
    (taken : step voters before action = some after)
    (won : elected (.stable voters) winner = true)
    (known : KeepsWinner (before.nodes winner.candidate) winner) :
    KeepsWinner (after.nodes winner.candidate) winner := by
  refine ⟨UInt64.le_trans known.1 (term_monotone (.next .here action taken) winner.candidate), ?_⟩
  intro same c active
  have steady : (before.nodes winner.candidate).hard.term = winner.term :=
    UInt64.le_antisymm (same ▸ term_monotone (.next .here action taken) winner.candidate) known.1
  have beforeWin := known.2 steady
  cases step_facts taken
  case start peer hard campaign started =>
    by_cases localCandidate : winner.candidate = peer
    · subst peer
      obtain ⟨raised, _, _, _⟩ := startElection_raises_term _ _ _ _ _ _ started
      have atWinner : hard.term = winner.term := by simpa [Cluster.start, Cluster.saveCampaign, Cluster.update] using same
      exact (UInt64.ne_of_lt raised (steady.trans atWinner.symm)).elim
    · exact beforeWin c (by simpa [Cluster.start, Cluster.saveCampaign, Cluster.update, localCandidate] using active)
  case grant grant campaign queued was pending =>
    by_cases localCandidate : winner.candidate = grant.candidate
    · have sameCampaign := beforeWin campaign (by simpa only [localCandidate] using was)
      exact (pending (sameCampaign.symm ▸ won)).elim
    · exact beforeWin c (by simpa [Cluster.countGrant, Cluster.saveCampaign, Cluster.update, localCandidate] using active)
  case vote peer request queued =>
    have prior : (before.nodes winner.candidate).campaign = some c := by
      by_cases samePeer : winner.candidate = peer
      · subst peer
        unfold Cluster.handleRequest at active
        dsimp only at active
        split at active <;> simp [Cluster.sendGrant, Cluster.update] at active <;> exact active.2
      · unfold Cluster.handleRequest at active
        dsimp only at active
        split at active <;> simpa [Cluster.sendGrant, Cluster.update, samePeer] using active
    exact beforeWin c prior
  case propose peer command next written =>
    by_cases samePeer : winner.candidate = peer
    · subst peer
      have kept := (Node.propose_writes_command written).2.2.2
      exact beforeWin c (by simpa [Cluster.recordProposal, Cluster.update, ← kept] using active)
    · exact beforeWin c (by simpa [Cluster.recordProposal, Cluster.update, samePeer] using active)
  case receive append queued =>
    by_cases samePeer : winner.candidate = append.recipient
    · rw [samePeer] at beforeWin
      exact beforeWin c (Node.receiveAppend_campaign _ _ _ (by simpa [Cluster.handleAppend, Cluster.update, samePeer] using active))
    · exact beforeWin c (by simpa [Cluster.handleAppend, Cluster.update, samePeer] using active)
  case matchReply append queued countable =>
    apply beforeWin c
    by_cases samePeer : winner.candidate = append.sender <;> simpa [Cluster.update, Node.recordMatch, samePeer] using active
  case commit peer index planned advanced =>
    apply beforeWin c
    by_cases samePeer : winner.candidate = peer <;> simpa [Cluster.recordCommit, Cluster.update, samePeer] using active
  case crash peer =>
    by_cases samePeer : winner.candidate = peer
    · simp [Cluster.update, samePeer, Node.afterCrash] at active
    · exact beforeWin c (by simpa [Cluster.update, samePeer] using active)
  case restart peer =>
    apply beforeWin c
    by_cases samePeer : winner.candidate = peer <;> simpa [Cluster.update, samePeer] using active
  case send | drop | unchanged => exact beforeWin c active

private theorem reached_keeps_winner {voters after} (reached : Reached voters after)
    (winner : Campaign) (member : winner ∈ after.winners) : KeepsWinner (after.nodes winner.candidate) winner := by
  induction reached with
  | initial => simp at member
  | next prior action taken ih =>
    rcases new_winner (step_facts taken) (.next prior action taken) member with old | ⟨active, term⟩
    · exact keep_old_winner taken (winning_campaign_has_grants prior winner old).1 (ih old)
    · exact ⟨UInt64.le_of_eq term.symm, fun _ _ current => Option.some.inj (current.symm.trans active)⟩

/-- Every term in a run has at most one winning set of votes. The
candidate does not count another reply after it becomes leader. -/
theorem winning_campaign_unique {voters cluster} (reached : Reached voters cluster)
    (a b : Campaign) (first : a ∈ cluster.winners) (second : b ∈ cluster.winners) (term : a.term = b.term) : a = b := by
  induction reached with
  | initial => simp at first
  | next prior action taken ih =>
    have now := Reached.next prior action taken
    have facts := step_facts taken
    have candidate := election_safety now a b first second term
    rcases new_winner facts now first with oldA | ⟨liveA, termA⟩ <;>
      rcases new_winner facts now second with oldB | ⟨liveB, termB⟩
    · exact ih oldA oldB
    · have known := keep_old_winner taken (winning_campaign_has_grants prior a oldA).1 (reached_keeps_winner prior a oldA)
      exact (known.2 (by simpa only [candidate, term] using termB) b (by simpa only [candidate] using liveB)).symm
    · have known := keep_old_winner taken (winning_campaign_has_grants prior b oldB).1 (reached_keeps_winner prior b oldB)
      exact known.2 (by simpa only [← candidate, ← term] using termA) a (by simpa only [← candidate] using liveA)
    · exact Option.some.inj (liveA.symm.trans (candidate.symm ▸ liveB))

end QuorumKit.ClusterHistory
