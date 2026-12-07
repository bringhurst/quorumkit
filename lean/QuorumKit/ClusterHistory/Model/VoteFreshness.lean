import QuorumKit.ClusterHistory.Log.TermOrder
import QuorumKit.ClusterHistory.Log.WriteIndexes

/-!
# Which logs a vote compared

A vote request describes the candidate's disk when its campaign starts.
The voter compares that old tip with its own tip when the packet arrives.
A grant can then outlive either log. Follow it back to the two disks
used in the comparison. The candidate's self vote compares its disk
with itself.
-/

namespace QuorumKit.ClusterHistory

private def RequestFrom (voters : List Peer) (before : Cluster) (request : VoteRequest) : Prop :=
  ∃ hard campaign, startElection (before.nodes request.candidate).hard (.stable voters) request.candidate maxTerm =
      some (hard, campaign) ∧
    request.term = campaign.term ∧
    request.lastLogTerm = (before.nodes request.candidate).hard.lastLogTerm ∧
    request.lastLogIndex = (before.nodes request.candidate).hard.lastLogIndex

/-- The timeout step saves the campaign term and leaves the candidate's
log in place. Keep this point to follow the log to a win. -/
private def CampaignStart (voters : List Peer) (peer : Peer) (term : UInt64) (before after : Cluster) : Prop :=
  ∃ hard c, startElection (before.nodes peer).hard (.stable voters) peer maxTerm = some (hard, c) ∧
    c.term = term ∧ after = before.start voters peer hard c

private theorem request_source_step {voters before after} (taken : StepFacts voters before after)
    {peer request} (queued : Message.request peer request ∈ after.network) :
    Message.request peer request ∈ before.network ∨
      (CampaignStart voters request.candidate request.term before after ∧ RequestFrom voters before request) := by
  cases taken with
  | start peer hard c started =>
    rcases List.mem_append.mp queued with new | old
    · obtain ⟨_, _, eq⟩ := List.mem_map.mp new
      have same := (Message.request.inj eq).2
      subst request
      have ⟨index, term⟩ := startElection_keeps_tip started
      exact Or.inr ⟨⟨hard, c, started, rfl, rfl⟩, ⟨hard, c, started, rfl, term, index⟩⟩
    · exact Or.inl old
  | vote _ _ _ =>
    left
    unfold Cluster.handleRequest at queued
    dsimp only at queued
    split at queued <;> simpa [Cluster.sendGrant, Cluster.update] using queued
  | receive _ _ =>
    left
    unfold Cluster.handleAppend at queued
    dsimp only at queued
    split at queued <;> simpa using queued
  | send _ _ _ _ _ _ _ _ _ => exact Or.inl (by simpa using queued)
  | drop slot => exact Or.inl ((List.eraseIdx_sublist before.network slot).subset queued)
  | grant _ _ _ _ _ | propose _ _ _ _ | matchReply _ _ _ | commit _ _ _ _ | crash _ | restart _ | unchanged =>
    exact Or.inl queued

private theorem request_follows_start {voters cluster} (reached : Reached voters cluster)
    {peer request} (queued : Message.request peer request ∈ cluster.network) :
    ∃ before launched, Reached voters before ∧ Continues voters before launched ∧ Continues voters launched cluster ∧
      CampaignStart voters request.candidate request.term before launched ∧ RequestFrom voters before request := by
  induction reached with
  | initial => simp at queued
  | next prior action taken ih =>
    rcases request_source_step (step_facts taken) queued with old | new
    · obtain ⟨before, launched, reached, timeout, later, source, sent⟩ := ih old
      exact ⟨before, launched, reached, timeout, .next later action taken, source, sent⟩
    · exact ⟨_, _, prior, .next .here action taken, .here, new⟩

/-- A grant compares the voter log with the candidate log at the start
of this campaign. The vote writes the term and leaves the log in place. -/
structure ComparedGrant (voters : List Peer) (grant : Grant) (started voted : Cluster) : Prop where
  campaign : ∃ hard campaign, startElection (started.nodes grant.candidate).hard (.stable voters)
    grant.candidate maxTerm = some (hard, campaign) ∧ campaign.term = grant.term
  candidateReached : Reached voters started
  sinceStart : Continues voters started voted
  launched : ∃ live, Continues voters live voted ∧ (live.nodes grant.candidate).hard.term = grant.term ∧
    (live.nodes grant.candidate).entries = (started.nodes grant.candidate).entries
  voterTerm : (voted.nodes grant.voter).hard.term = grant.term
  fresh : (voted.nodes grant.voter).hard.lastLogTerm < (started.nodes grant.candidate).hard.lastLogTerm ∨
    ((voted.nodes grant.voter).hard.lastLogTerm = (started.nodes grant.candidate).hard.lastLogTerm ∧
      (voted.nodes grant.voter).entries.length ≤ (started.nodes grant.candidate).entries.length)

private theorem grant_source_step {voters before after} {action : Action} (reached : Reached voters before)
    (taken : step voters before action = some after) {grant} (member : grant ∈ after.grants) :
    grant ∈ before.grants ∨ ∃ started, ComparedGrant voters grant started after ∧
      (after.nodes grant.voter).entries = (before.nodes grant.voter).entries := by
  have facts := step_facts taken
  cases facts with
  | start peer hard campaign started =>
    rcases List.mem_cons.mp member with rfl | old
    · obtain ⟨_, _, term, _⟩ := startElection_raises_term _ _ _ _ _ _ started
      obtain ⟨_, tipTerm⟩ := startElection_keeps_tip started
      have saved : ((before.start voters peer hard campaign).nodes peer).hard.term = campaign.term := by
        simp [Cluster.start, Cluster.saveCampaign, Cluster.update, term]
      have entries : ((before.start voters peer hard campaign).nodes peer).entries = (before.nodes peer).entries := by
        simp [Cluster.start, Cluster.saveCampaign, Cluster.update]
      exact Or.inr ⟨before, ⟨⟨hard, campaign, started, rfl⟩, reached, .next .here action taken,
        ⟨_, .here, saved, entries⟩, saved,
        Or.inr (by simp [Cluster.start, Cluster.saveCampaign, Cluster.update, tipTerm])⟩, entries⟩
    · exact Or.inl old
  | vote peer request queued =>
    by_cases granted : (QuorumKit.step (before.nodes peer).hard request).2 = true
    · simp only [Cluster.handleRequest, granted, ite_true, Cluster.sendGrant, Cluster.update, List.mem_cons] at member
      rcases member with rfl | old
      · obtain ⟨start, live, earlier, timeout, toVoter, source, hard, c, started, electionTerm, tipTerm, tipIndex⟩ :=
          request_follows_start reached queued
        obtain ⟨raisedHard, startedCampaign, launched, raisedTerm, rfl⟩ := source
        have savedTerm := (startElection_raises_term _ _ _ _ _ _ launched).2.2.1
        obtain ⟨_, fresh⟩ := step_grant_needs_current_term_and_log _ _ granted
        have ⟨recordedTerm, _⟩ := step_grant_records_vote _ _ granted
        have sourceTip := disk_tip earlier request.candidate
        have voterTip := disk_tip reached peer
        refine Or.inr ⟨start, ⟨⟨hard, c, started, electionTerm.symm⟩, earlier,
          timeout.trans (.next toVoter action taken), ⟨_, .next toVoter action taken, ?_, ?_⟩,
          by simp [Cluster.handleRequest, granted, Cluster.sendGrant, Cluster.update, recordedTerm], ?_⟩,
          by simp [Cluster.handleRequest, granted, Cluster.sendGrant, Cluster.update]⟩
        · simpa [Cluster.start, Cluster.saveCampaign, Cluster.update] using savedTerm.symm.trans raisedTerm
        · simp [Cluster.start, Cluster.saveCampaign, Cluster.update]

        -- The vote step only writes the term and vote. Compare the same
        -- terms and convert the fixed-width indexes to disk lengths.
        have unchanged : (QuorumKit.step (before.nodes peer).hard request).1.lastLogTerm =
            (before.nodes peer).hard.lastLogTerm := by
          unfold QuorumKit.step
          split <;> rfl
        simp only [Cluster.handleRequest, granted, ite_true, Cluster.sendGrant, Cluster.update, unchanged]
        unfold logIsCurrent at fresh
        rw [tipTerm, tipIndex] at fresh
        rcases fresh with later | ⟨same, index⟩
        · exact Or.inl later
        · exact Or.inr ⟨same, by simpa only [← sourceTip.index, ← voterTip.index] using
            UInt64.le_iff_toNat_le.mp index⟩
      · exact Or.inl old
    · exact Or.inl (by simpa [Cluster.handleRequest, granted, Cluster.update] using member)
  | grant _ _ _ _ _ | propose _ _ _ _ | send _ _ _ _ _ _ _ _ _ | receive _ _ | matchReply _ _ _
  | commit _ _ _ _ | drop _ | crash _ | restart _ | unchanged => exact Or.inl member

/-- Find the actual comparison behind a historical grant, even if the
request and reply have since left the network. -/
theorem grant_follows_comparison {voters cluster} (reached : Reached voters cluster) {grant : Grant}
    (member : grant ∈ cluster.grants) :
    ∃ started voted, ComparedGrant voters grant started voted ∧ Continues voters voted cluster := by
  induction reached with
  | initial => simp at member
  | next prior action taken ih =>
    rcases grant_source_step prior taken member with old | new
    · obtain ⟨started, voted, compared, later⟩ := ih old
      exact ⟨started, voted, compared, .next later action taken⟩
    · obtain ⟨started, compared, _⟩ := new
      exact ⟨started, _, compared, .here⟩

/-- Find the step that first adds the grant along this part of the run.
The voter still has the log it compared just before the vote. -/
theorem grant_follows_comparison_after {voters first last} (reached : Reached voters first)
    (path : Continues voters first last) {grant : Grant} (missing : grant ∉ first.grants)
    (member : grant ∈ last.grants) :
    ∃ before voted started action, Continues voters first before ∧ step voters before action = some voted ∧
      Continues voters voted last ∧ grant ∉ before.grants ∧ ComparedGrant voters grant started voted ∧
      (voted.nodes grant.voter).entries = (before.nodes grant.voter).entries := by
  induction path with
  | here => exact (missing member).elim
  | @next previous _ prior action taken ih =>
    by_cases old : grant ∈ previous.grants
    · obtain ⟨before, voted, started, event, firstToVote, tookVote, afterVote, absent, compared, entries⟩ := ih old
      exact ⟨before, voted, started, event, firstToVote, tookVote, .next afterVote action taken, absent, compared, entries⟩
    · rcases grant_source_step (prior.reached reached) taken member with already | ⟨started, compared, entries⟩
      · exact (old already).elim
      · exact ⟨_, _, started, action, prior, taken, .here, old, compared, entries⟩

/-- If the voter has an entry, the candidate's last term is newer than
that entry's term, or its last term equals that term and its log reaches
the entry's index. This compares the actual logs used for the vote. -/
theorem ComparedGrant.log_floor {voters grant started voted} (compared : ComparedGrant voters grant started voted)
    {offset : Nat} {entry : Entry} (present : (voted.nodes grant.voter).entries[offset]? = some entry) :
    entry.term < (started.nodes grant.candidate).hard.lastLogTerm ∨
      (entry.term = (started.nodes grant.candidate).hard.lastLogTerm ∧
        offset < (started.nodes grant.candidate).entries.length) := by
  have reached := compared.sinceStart.reached compared.candidateReached
  have maxTerm := entry_term_le_tip reached grant.voter (List.mem_of_getElem? present)
  rcases compared.fresh with newer | ⟨same, longer⟩
  · exact Or.inl (UInt64.lt_of_le_of_lt maxTerm newer)
  · rw [same] at maxTerm
    by_cases equal : entry.term = (started.nodes grant.candidate).hard.lastLogTerm
    · obtain ⟨within, _⟩ := List.getElem?_eq_some_iff.mp present
      exact Or.inr ⟨equal, Nat.lt_of_lt_of_le within longer⟩
    · exact Or.inl (UInt64.lt_of_le_of_ne maxTerm equal)

/-- A candidate cannot begin its election with an entry from the term
of the campaign it is about to start. -/
theorem ComparedGrant.tip_before_election {voters grant started voted}
    (compared : ComparedGrant voters grant started voted) :
    (started.nodes grant.candidate).hard.lastLogTerm < grant.term := by
  obtain ⟨hard, campaign, startedElection, same⟩ := compared.campaign
  obtain ⟨raised, _, term, _⟩ := startElection_raises_term _ _ _ _ _ _ startedElection
  have older := tip_term_le_term compared.candidateReached grant.candidate
  exact UInt64.lt_of_le_of_lt older ((same.symm.trans term).symm ▸ raised)

/-- A campaign that is still active in the vote's term has kept its
log from the time it asked for the vote. -/
theorem ComparedGrant.live_campaign_extends_start {voters grant started voted after}
    (compared : ComparedGrant voters grant started voted) (later : Continues voters voted after)
    (sameTerm : (after.nodes grant.candidate).hard.term = grant.term)
    (active : (after.nodes grant.candidate).campaign.isSome = true) :
    (started.nodes grant.candidate).entries <+: (after.nodes grant.candidate).entries := by
  obtain ⟨live, sinceLaunch, saved, sameLog⟩ := compared.launched
  have growth := (campaign_grows_prefix (sinceLaunch.trans later) grant.candidate (sameTerm.trans saved.symm) active).2
  exact sameLog ▸ growth

end QuorumKit.ClusterHistory
