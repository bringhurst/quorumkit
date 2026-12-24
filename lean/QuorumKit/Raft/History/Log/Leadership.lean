import QuorumKit.Raft.History.Election.ElectionSafety

/-!
# Which election authorized a write

Candidates start elections and leaders order commands. To connect a
command to a vote quorum, we need to know which election the leader was
using at the time of the write. In the model a live campaign belongs to
its own replica and its term matches the one on disk. When a campaign
wins, the model saves it in the history before it can order a command.

Crash and restart can clear leadership. They cannot erase the fact that
a command was written by a replica that had won that term. Each archived
proposal names that winner.
-/

namespace QuorumKit.Raft.History

/-- A live campaign runs on the candidate and in the term it claims. A
winning campaign is already in the history. -/
private def Current (voters : List Peer) (winners : List Campaign) (peer : Peer) (node : Node) : Prop :=
  ∀ c, node.campaign = some c → c.candidate = peer ∧ c.term = node.hard.term ∧
    (elected (.stable voters) c = true → c ∈ winners)

/-- The leader whose election authorized the write is also the one that
stamped the entry's term. -/
def ElectedWriter (winners : List Campaign) (write : Proposal) : Prop :=
  ∃ c ∈ winners, c.term = write.entry.term ∧ c.candidate = write.leader

private structure Authorized (voters : List Peer) (cluster : Cluster) : Prop where
  live : ∀ peer, Current voters cluster.winners peer (cluster.nodes peer)
  writes : ∀ write ∈ cluster.proposals, ElectedWriter cluster.winners write

private theorem current_after_disk_change {voters winners peer node next}
    (known : Current voters winners peer node)
    (same : ∀ c, next.campaign = some c → node.campaign = some c ∧ next.hard.term = node.hard.term) :
    Current voters winners peer next := by
  intro c active
  obtain ⟨was, term⟩ := same c active
  obtain ⟨owner, raised, won⟩ := known c was
  exact ⟨owner, raised.trans term.symm, won⟩

private theorem authorized_update {voters cluster peer node} (known : Authorized voters cluster)
    (current : Current voters cluster.winners peer node) : Authorized voters (cluster.update peer node) := by
  refine ⟨?_, known.writes⟩
  intro id
  by_cases atPeer : id = peer
  · subst id
    simpa [Cluster.update, Cluster.winners] using current
  · simpa [Cluster.update, Cluster.winners, atPeer] using known.live id

/-- Save a new campaign. In addition to the new winner, keep every older
winner available to justify the writes already in the history. -/
private theorem authorized_save {voters cluster peer node c} (known : Authorized voters cluster)
    (owner : c.candidate = peer) (term : c.term = node.hard.term) :
    Authorized voters (cluster.saveCampaign voters peer node c) := by
  have keep : ∀ old ∈ cluster.winners, old ∈ (cluster.saveCampaign voters peer node c).winners := by
    intro old member
    by_cases won : elected (.stable voters) c = true
    · simp [won, member]
    · simpa [won] using member

  refine ⟨?_, ?_⟩
  · intro id current active
    by_cases atPeer : id = peer
    · subst id
      have same : current = c := by simpa [Cluster.saveCampaign, Cluster.update] using active.symm
      subst current
      refine ⟨owner, ?_, ?_⟩
      · simpa [Cluster.saveCampaign, Cluster.update] using term
      · intro won
        simp [won]
    · have previous : (cluster.nodes id).campaign = some current := by
        simpa [Cluster.saveCampaign, Cluster.update, atPeer] using active
      obtain ⟨idMatches, sameTerm, archived⟩ := known.live id current previous
      refine ⟨idMatches, ?_, fun won => keep current (archived won)⟩
      simpa [Cluster.saveCampaign, Cluster.update, atPeer] using sameTerm
  · intro write member
    obtain ⟨older, archived, origin⟩ := known.writes write member
    exact ⟨older, keep older archived, origin⟩

private theorem authorized_start {voters cluster peer hard c} (known : Authorized voters cluster)
    (started : startElection (cluster.nodes peer).hard (.stable voters) peer maxTerm = some (hard, c)) :
    Authorized voters (cluster.start voters peer hard c) := by
  obtain ⟨_, _, term, _⟩ := startElection_raises_term _ _ _ _ _ _ started
  obtain ⟨owner, _⟩ := startElection_self_vote _ _ _ _ _ _ started
  let updated := cluster.update peer { cluster.nodes peer with hard, campaign := none }
  have saved : Authorized voters updated := authorized_update known (by simp [Current])
  have elected := authorized_save (node := { cluster.nodes peer with hard, matchIndex := fun _ => 0 }) saved owner term
  exact ⟨elected.live, elected.writes⟩

private theorem authorized_vote {voters cluster peer request} (known : Authorized voters cluster) :
    Authorized voters (cluster.handleRequest peer request) := by
  let node := cluster.nodes peer
  let hard := (QuorumKit.Raft.step node.hard request).1
  let campaign := if hard.term = node.hard.term then node.campaign else none
  let matchIndex := if campaign.isSome then node.matchIndex else fun _ => 0
  let updated := cluster.update peer { node with hard, campaign, matchIndex }
  have saved : Authorized voters updated := authorized_update known
    (current_after_disk_change (known.live peer) (by
      intro c active
      change campaign = some c at active
      unfold campaign at active
      split at active
      · rename_i same
        exact ⟨active, same⟩
      · contradiction))

  change Authorized voters (if (QuorumKit.Raft.step node.hard request).2 then
    updated.sendGrant ⟨peer, request.term, request.candidate⟩ else updated)
  split
  · exact ⟨saved.live, saved.writes⟩
  · exact saved

private theorem authorized_propose {voters cluster peer command next} (known : Authorized voters cluster)
    (written : (cluster.nodes peer).propose voters command = some next) :
    Authorized voters (cluster.recordProposal peer command next) := by
  -- The new entry's term comes from the disk. The live campaign needs
  -- the same term, and its win needs to be recorded before this write.
  obtain ⟨c, active, won⟩ := Node.propose_uses_quorum written
  obtain ⟨owner, term, winner⟩ := known.live peer c active
  obtain ⟨_, sameTerm, _, campaign⟩ := Node.propose_writes_command written
  have updated := authorized_update (node := next) (peer := peer) known
    (current_after_disk_change (known.live peer) (fun _ current => ⟨campaign.symm.trans current, sameTerm⟩))

  refine ⟨updated.live, ?_⟩
  intro write member
  rcases List.mem_cons.mp member with rfl | older
  · exact ⟨c, winner won, term, owner⟩
  · exact known.writes write older

private theorem authorized_step {voters before after} (known : Authorized voters before)
    (facts : StepFacts voters before after) : Authorized voters after := by
  cases facts with
  | start _ _ _ started => exact authorized_start known started
  | vote _ _ _ => exact authorized_vote known
  | grant grant c _ active _ =>
    -- Counting a vote updates a campaign in place. Recording a win does
    -- not let a reply change that campaign's term or candidate.
    obtain ⟨owner, term, _⟩ := known.live grant.candidate c active
    obtain ⟨samePeer, sameTerm⟩ := recordGrant_keeps_candidate_term (.stable voters) c
      ⟨grant.voter, grant.term, grant.term, true⟩
    exact authorized_save known (samePeer.trans owner) (sameTerm.trans term)
  | propose _ _ _ written => exact authorized_propose known written
  | send _ _ _ _ _ _ _ _ _ | drop _ | unchanged => exact ⟨known.live, known.writes⟩
  | receive append _ =>
    let node := before.nodes append.recipient
    have updated := authorized_update (peer := append.recipient) (node := node.receiveAppend append) known
      (current_after_disk_change (known.live append.recipient) (by
        intro c active
        exact ⟨node.receiveAppend_campaign append c active,
          congrArg State.term (node.receiveAppend_campaign_keeps_log append c active).1⟩))
    exact ⟨updated.live, updated.writes⟩
  | matchReply append _ _ => exact authorized_update known (known.live append.sender)
  | commit peer index _ _ =>
    have updated := authorized_update (peer := peer) (node := { before.nodes peer with committed := index }) known
      (known.live peer)
    exact ⟨updated.live, updated.writes⟩
  | crash _ => exact authorized_update known (by simp [Current, Node.afterCrash])
  | restart peer => exact authorized_update known (known.live peer)

private theorem reached_authorized {voters cluster} (reached : StorageReached voters cluster) : Authorized voters cluster := by
  induction reached with
  | initial => exact ⟨by simp [Current], by simp⟩
  | next _ _ taken ih => exact authorized_step ih (step_facts taken)
  | appendFailure _ _ _ taken ih =>
    obtain ⟨_, _, _, _, failed, rfl⟩ := failAppend_result taken
    exact authorized_update ih (by simp [Current, failed_append_ends_campaign failed])

/-- An active campaign uses the local peer and term. Its win is part of
this history before the replica starts acting as leader. -/
theorem StorageReached.active_campaign_identity {voters cluster} (reached : StorageReached voters cluster)
    (peer : Peer) (campaign : Campaign)
    (active : (cluster.nodes peer).campaign = some campaign) :
    campaign.candidate = peer ∧ campaign.term = (cluster.nodes peer).hard.term ∧
      (elected (.stable voters) campaign = true → campaign ∈ cluster.winners) :=
  (reached_authorized reached).live peer campaign active

/-- Each proposal has a winning campaign for the replica and term that
wrote it, even if the replica stopped leading after the write. -/
theorem StorageReached.proposal_has_elected_writer {voters cluster} (reached : StorageReached voters cluster)
    (write : Proposal) (member : write ∈ cluster.proposals) : ElectedWriter cluster.winners write :=
  (reached_authorized reached).writes write member

/-- In any one term, all original writes come from the same replica. A
replica that copies an entry during append handling is not its writer. -/
theorem StorageReached.proposals_same_term_same_writer {voters cluster} (reached : StorageReached voters cluster)
    (a b : Proposal) (first : a ∈ cluster.proposals) (second : b ∈ cluster.proposals)
    (sameTerm : a.entry.term = b.entry.term) : a.leader = b.leader := by
  obtain ⟨leaderA, wonA, termA, ownerA⟩ := reached.proposal_has_elected_writer a first
  obtain ⟨leaderB, wonB, termB, ownerB⟩ := reached.proposal_has_elected_writer b second
  have same := reached.election_safety leaderA leaderB wonA wonB (termA.trans (sameTerm.trans termB.symm))
  exact ownerA.symm.trans (same.trans ownerB)

theorem active_campaign_identity {voters cluster} (reached : Reached voters cluster) (peer : Peer) (campaign : Campaign)
    (active : (cluster.nodes peer).campaign = some campaign) :
    campaign.candidate = peer ∧ campaign.term = (cluster.nodes peer).hard.term ∧
      (elected (.stable voters) campaign = true → campaign ∈ cluster.winners) :=
  reached.with_storage.active_campaign_identity peer campaign active

theorem proposal_has_elected_writer {voters cluster} (reached : Reached voters cluster)
    (write : Proposal) (member : write ∈ cluster.proposals) : ElectedWriter cluster.winners write :=
  reached.with_storage.proposal_has_elected_writer write member

theorem proposals_same_term_same_writer {voters cluster} (reached : Reached voters cluster)
    (a b : Proposal) (first : a ∈ cluster.proposals) (second : b ∈ cluster.proposals)
    (sameTerm : a.entry.term = b.entry.term) : a.leader = b.leader :=
  reached.with_storage.proposals_same_term_same_writer a b first second sameTerm

/-- Losing a campaign never removes its win from the history. -/
theorem StorageContinues.winner_stays_in_history {voters before after} (later : StorageContinues voters before after)
    {campaign : Campaign} (member : campaign ∈ before.winners) : campaign ∈ after.winners := by
  induction later with
  | here => exact member
  | next _ _ taken ih =>
    cases step_facts taken <;> try exact ih
    case start peer hard c started =>
      change (campaign ∈ (Cluster.saveCampaign _ voters peer _ c).winners)
      rw [Cluster.savedWinners]
      split
      · exact List.mem_cons_of_mem _ ih
      · exact ih
    case grant grant c _ active _ =>
      simp only [Cluster.countGrant, Cluster.savedWinners]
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

theorem winner_stays_in_history {voters before after} (later : Continues voters before after)
    {campaign : Campaign} (member : campaign ∈ before.winners) : campaign ∈ after.winners :=
  later.with_storage.winner_stays_in_history member

end QuorumKit.Raft.History
