import QuorumKit.Raft.History.Log.WriteIndexes

/-!
# A completed campaign stops counting votes

Election safety identifies the candidate for a term. For this model the
full winning vote set is fixed as well. Winning stops vote counting, and
a crash or step-down ends the campaign. An interrupted append also ends
the recipient's campaign. A candidate cannot replace a winning campaign
at the same term.
-/

namespace QuorumKit.Raft.History

/-- The candidate's term has reached the winning term. If it still has
an active campaign in that term, the votes are the ones it won with. -/
private def KeepsWinner (node : Node) (winner : Campaign) : Prop :=
  winner.term ≤ node.hard.term ∧ (node.hard.term = winner.term → ∀ c, node.campaign = some c → c = winner)

/-- A newly recorded win names the live campaign at the end of the step. -/
private theorem new_winner {voters before after} (facts : StepFacts voters before after)
    (reached : StorageReached voters after) {winner : Campaign} (member : winner ∈ after.winners) :
    winner ∈ before.winners ∨ ((after.nodes winner.candidate).campaign = some winner ∧
      (after.nodes winner.candidate).hard.term = winner.term) := by
  have identify (peer : Peer) (active : (after.nodes peer).campaign = some winner) :
      (after.nodes winner.candidate).campaign = some winner ∧ (after.nodes winner.candidate).hard.term = winner.term := by
    obtain ⟨owner, term, _⟩ := reached.active_campaign_identity peer winner active
    simpa only [owner] using And.intro active term.symm
  cases facts <;> try exact Or.inl member
  case start peer hard campaign started =>
    change (winner ∈ (Cluster.saveCampaign _ voters peer _ campaign).winners) at member
    rw [Cluster.savedWinners] at member
    split at member
    · rcases List.mem_cons.mp member with rfl | old
      · exact Or.inr (identify peer (by simp [Cluster.start, Cluster.saveCampaign, Cluster.update]))
      · exact Or.inl old
    · exact Or.inl member
  case grant grant campaign queued active pending =>
    simp only [Cluster.countGrant, Cluster.savedWinners] at member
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

  -- Use the term on the candidate's disk to recover the campaign just before this win.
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

private theorem failed_append_keeps_winner {before after slot disk winner}
    (taken : failAppend before slot disk = some after)
    (known : KeepsWinner (before.nodes winner.candidate) winner) :
    KeepsWinner (after.nodes winner.candidate) winner := by
  obtain ⟨append, stopped, _, _, failed, rfl⟩ := failAppend_result taken
  by_cases localCandidate : winner.candidate = append.recipient
  · have term := UInt64.le_trans known.1 (localCandidate ▸ (failed_append_preserves_vote failed).1)
    simpa [KeepsWinner, Cluster.update, localCandidate, failed_append_ends_campaign failed] using term
  · simpa [Cluster.update, localCandidate] using known

private theorem reached_keeps_winner {voters after} (reached : StorageReached voters after)
    (winner : Campaign) (member : winner ∈ after.winners) : KeepsWinner (after.nodes winner.candidate) winner := by
  induction reached with
  | initial => simp at member
  | next prior action taken ih =>
    rcases new_winner (step_facts taken) (.next prior action taken) member with old | ⟨active, term⟩
    · exact keep_old_winner taken (prior.winning_campaign_has_grants winner old).1 (ih old)
    · exact ⟨UInt64.le_of_eq term.symm, fun _ _ current => Option.some.inj (current.symm.trans active)⟩
  | appendFailure _ _ _ taken ih =>
    obtain ⟨_, _, _, _, _, updated⟩ := failAppend_result taken
    rw [updated] at member
    exact failed_append_keeps_winner taken (ih member)

/-- Every term in a run has at most one winning set of votes. The
candidate does not count another reply after it becomes leader. -/
theorem StorageReached.winning_campaign_unique {voters cluster} (reached : StorageReached voters cluster)
    (a b : Campaign) (first : a ∈ cluster.winners) (second : b ∈ cluster.winners) (term : a.term = b.term) : a = b := by
  induction reached with
  | initial => simp at first
  | next prior action taken ih =>
    have now := StorageReached.next prior action taken
    have facts := step_facts taken
    have candidate := now.election_safety a b first second term
    rcases new_winner facts now first with oldA | ⟨liveA, termA⟩ <;>
      rcases new_winner facts now second with oldB | ⟨liveB, termB⟩
    · exact ih oldA oldB
    · have known := keep_old_winner taken (prior.winning_campaign_has_grants a oldA).1 (reached_keeps_winner prior a oldA)
      exact (known.2 (by simpa only [candidate, term] using termB) b (by simpa only [candidate] using liveB)).symm
    · have known := keep_old_winner taken (prior.winning_campaign_has_grants b oldB).1 (reached_keeps_winner prior b oldB)
      exact known.2 (by simpa only [← candidate, ← term] using termA) a (by simpa only [← candidate] using liveA)
    · exact Option.some.inj (liveA.symm.trans (candidate.symm ▸ liveB))
  | appendFailure _ _ _ taken ih =>
    obtain ⟨_, _, _, _, _, rfl⟩ := failAppend_result taken
    exact ih first second

theorem winning_campaign_unique {voters cluster} (reached : Reached voters cluster)
    (a b : Campaign) (first : a ∈ cluster.winners) (second : b ∈ cluster.winners) (term : a.term = b.term) : a = b :=
  reached.with_storage.winning_campaign_unique a b first second term

/-- The log recorded at the instant the candidate won. -/
structure WonWith (cluster : Cluster) (victory : Victory) : Prop where
  live : (cluster.nodes victory.campaign.candidate).campaign = some victory.campaign
  term : (cluster.nodes victory.campaign.candidate).hard.term = victory.campaign.term
  entries : (cluster.nodes victory.campaign.candidate).entries = victory.entries

theorem Victory.winner {cluster : Cluster} {victory : Victory} (member : victory ∈ cluster.victories) :
    victory.campaign ∈ cluster.winners := List.mem_map_of_mem member

private theorem added_victory {voters before after action} (reached : StorageReached voters before)
    (taken : step voters before action = some after) {victory : Victory} (member : victory ∈ after.victories) :
    victory ∈ before.victories ∨ WonWith after victory := by
  have identify (peer : Peer) (active : (after.nodes peer).campaign = some victory.campaign)
      (entries : (after.nodes peer).entries = victory.entries) : WonWith after victory := by
    have next := StorageReached.next reached action taken
    obtain ⟨owner, term, _⟩ := next.active_campaign_identity peer victory.campaign active
    exact ⟨by simpa only [owner] using active, by simpa only [owner] using term.symm,
      by simpa only [owner] using entries⟩
  cases step_facts taken <;> try exact Or.inl member
  case start peer hard c started =>
    simp only [Cluster.start, Cluster.saveCampaign, Cluster.update] at member
    split at member
    · rcases List.mem_cons.mp member with rfl | old
      · exact Or.inr (identify peer (by simp [Cluster.start, Cluster.saveCampaign, Cluster.update])
          (by simp [Cluster.start, Cluster.saveCampaign, Cluster.update]))
      · exact Or.inl old
    · exact Or.inl member
  case grant grant c queued active pending =>
    simp only [Cluster.countGrant, Cluster.saveCampaign, Cluster.update] at member
    split at member
    · rcases List.mem_cons.mp member with rfl | old
      · exact Or.inr (identify grant.candidate (by simp [Cluster.countGrant, Cluster.saveCampaign, Cluster.update])
          (by simp [Cluster.countGrant, Cluster.saveCampaign, Cluster.update]))
      · exact Or.inl old
    · exact Or.inl member
  case vote peer request _ =>
    left
    unfold Cluster.handleRequest at member
    dsimp only at member
    split at member <;> exact member

/-- Find the win along this part of the run. If the win is new, this
point is at or after the first step in the path. -/
theorem StorageReached.victory_follows_step {voters before after last action} (reached : StorageReached voters before)
    (taken : step voters before action = some after) (path : StorageContinues voters after last)
    {win : Victory} (new : win ∉ before.victories) (member : win ∈ last.victories) :
    ∃ electedAt, StorageContinues voters after electedAt ∧ StorageContinues voters electedAt last ∧ WonWith electedAt win := by
  have reachedAfter := StorageReached.next reached action taken
  induction path with
  | here =>
    rcases added_victory reached taken member with old | won
    · exact (new old).elim
    · exact ⟨_, .here, .here, won⟩
  | @next priorState _ earlier event stepped ih =>
    rcases added_victory (earlier.reached reachedAfter) stepped member with older | won
    · obtain ⟨atWin, first, later, sound⟩ := ih older
      exact ⟨atWin, first, .next later event stepped, sound⟩
    · exact ⟨_, .next earlier event stepped, .here, won⟩
  | appendFailure prior slot disk failed ih =>
    obtain ⟨_, _, _, _, _, updated⟩ := failAppend_result failed
    obtain ⟨atWin, first, later, sound⟩ := ih (by simpa [updated, Cluster.update] using member)
    exact ⟨atWin, first, .appendFailure later slot disk failed, sound⟩

/-- A leader in the same campaign still extends its log from the win. -/
theorem StorageReached.victory_prefix_of_live_campaign {voters cluster} (reached : StorageReached voters cluster)
    {win : Victory} (member : win ∈ cluster.victories)
    (active : (cluster.nodes win.campaign.candidate).campaign = some win.campaign)
    (term : (cluster.nodes win.campaign.candidate).hard.term = win.campaign.term) :
    win.entries <+: (cluster.nodes win.campaign.candidate).entries := by
  have source : ∃ electedAt, StorageContinues voters electedAt cluster ∧ WonWith electedAt win := by
    clear active term
    induction reached with
    | initial => simp at member
    | next prior action taken ih =>
      rcases added_victory prior taken member with old | won
      · obtain ⟨electedAt, path, exactWin⟩ := ih old
        exact ⟨electedAt, .next path action taken, exactWin⟩
      · exact ⟨_, .here, won⟩
    | appendFailure prior slot disk failed ih =>
      -- A failed append can change a disk. Check which parts of the election record the
      -- failure leaves in place.
      obtain ⟨_, _, _, _, _, updated⟩ := failAppend_result failed
      obtain ⟨electedAt, path, exactWin⟩ := ih (by simpa [updated, Cluster.update] using member)
      exact ⟨electedAt, .appendFailure path slot disk failed, exactWin⟩
  obtain ⟨electedAt, path, exactWin⟩ := source
  exact exactWin.entries ▸ (path.campaign_grows_prefix win.campaign.candidate
    (term.trans exactWin.term.symm) (by simp [active])).2

theorem victory_prefix_of_live_campaign {voters cluster} (reached : Reached voters cluster) {win : Victory}
    (member : win ∈ cluster.victories) (active : (cluster.nodes win.campaign.candidate).campaign = some win.campaign)
    (term : (cluster.nodes win.campaign.candidate).hard.term = win.campaign.term) :
    win.entries <+: (cluster.nodes win.campaign.candidate).entries :=
  reached.with_storage.victory_prefix_of_live_campaign member active term

/-- Record the same victory through subsequent steps. -/
theorem StorageContinues.victory_stays_in_history {voters before after} (path : StorageContinues voters before after)
    {win : Victory} (member : win ∈ before.victories) : win ∈ after.victories := by
  induction path with
  | here => exact member
  | next prior _ taken ih =>
    cases step_facts taken <;> try exact ih
    case start peer hard c started =>
      simp only [Cluster.start, Cluster.saveCampaign, Cluster.update]
      split
      · exact List.mem_cons_of_mem _ ih
      · exact ih
    case grant grant c _ active _ =>
      simp only [Cluster.countGrant, Cluster.saveCampaign, Cluster.update]
      split
      · exact List.mem_cons_of_mem _ ih
      · exact ih
    case vote peer request _ =>
      unfold Cluster.handleRequest
      dsimp only
      split <;> exact ih
  | appendFailure _ _ _ taken ih =>
    obtain ⟨_, _, _, _, _, rfl⟩ := failAppend_result taken
    exact ih

theorem victory_stays_in_history {voters before after} (path : Continues voters before after)
    {win : Victory} (member : win ∈ before.victories) : win ∈ after.victories :=
  path.with_storage.victory_stays_in_history member

end QuorumKit.Raft.History
