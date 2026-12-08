import QuorumKit.ClusterHistory.Model.AppendFailure
import QuorumKit.ClusterHistory.Model.StepFacts

/-!
# Where votes came from

A replica keeps only its current term and vote on disk. Once it moves to a
newer term it can forget the previous vote because it will refuse every
request in that older term. An old reply can still reach a candidate that
has not heard about the new term.

The proof records all grants ever sent, including the candidate's own
vote. Adding a grant leaves the history consistent. Every vote in a
winning campaign came from such a grant.
-/

namespace QuorumKit.ClusterHistory

/-! ## The history invariant -/

/-- An old grant can outlive the vote on disk by surviving into a later term. -/
private def Holds (state : State) (grant : Grant) : Prop :=
  grant.term < state.term ∨ (grant.term = state.term ∧ state.votedFor = some grant.candidate)

private def Consistent (grants : List Grant) : Prop :=
  ∀ a ∈ grants, ∀ b ∈ grants, a.voter = b.voter → a.term = b.term → a.candidate = b.candidate

private def Supported (grants : List Grant) (campaign : Campaign) : Prop :=
  ∀ voter ∈ campaign.votes, (⟨voter, campaign.term, campaign.candidate⟩ : Grant) ∈ grants

/-- Follow votes from disk to network to campaign. The durable field
compares each past grant with the latest disk state. The candidates
and winners count only votes from that history. -/
private structure Sound (voters : List Peer) (cluster : Cluster) : Prop where
  consistent : Consistent cluster.grants
  durable : ∀ g ∈ cluster.grants, Holds (cluster.nodes g.voter).hard g
  network : ∀ g, .grant g ∈ cluster.network → g ∈ cluster.grants
  campaigns : ∀ peer c, (cluster.nodes peer).campaign = some c → c.candidate = peer ∧ Supported cluster.grants c
  winners : ∀ c ∈ cluster.winners, elected (.stable voters) c = true ∧ Supported cluster.grants c

/-! ## Changes to disk, history, and campaigns -/

/-- A disk update keeps old grants valid by preserving the term and vote
or moving to a later term. -/
private theorem holds_later {old next : State} {g : Grant} (held : Holds old g)
    (monotone : old.term ≤ next.term)
    (keeps : ∀ c, old.term = next.term → old.votedFor = some c → next.votedFor = some c) :
    Holds next g := by
  rcases held with past | ⟨term, vote⟩
  · exact Or.inl (UInt64.lt_of_lt_of_le past monotone)
  · by_cases same : old.term = next.term
    · exact Or.inr ⟨term.trans same, keeps _ same vote⟩
    · exact Or.inl (term ▸ UInt64.lt_of_le_of_ne monotone same)

/-- Compare a new grant with every older grant from the same voter and term.
They must all agree with the one vote on disk. -/
private theorem merge_grant {grants : List Grant} {g : Grant} {nodes : Peer → Node}
    (consistent : Consistent grants) (held : ∀ a ∈ grants, Holds (nodes a.voter).hard a)
    (term : g.term = (nodes g.voter).hard.term) (vote : (nodes g.voter).hard.votedFor = some g.candidate) :
    Consistent (g :: grants) := by
  have agrees : ∀ a ∈ grants, a.voter = g.voter → a.term = g.term → a.candidate = g.candidate := by
    intro a member voter same
    have h := held a member
    rw [voter] at h
    rcases h with past | ⟨_, other⟩
    · rw [same, term] at past
      exact (UInt64.lt_irrefl _ past).elim
    · exact Option.some.inj (other.symm.trans vote)

  -- Pairs of old grants agree by the previous invariant.
  intro a am b bm voter same
  simp only [List.mem_cons] at am bm
  rcases am with rfl | am <;> rcases bm with rfl | bm
  · rfl
  · exact (agrees b bm voter.symm same.symm).symm
  · exact agrees a am voter same
  · exact consistent a am b bm voter same

/-- Only the changed replica needs a fresh disk and campaign argument. -/
private theorem sound_update {voters cluster peer node} (sound : Sound voters cluster)
    (held : ∀ g ∈ cluster.grants, g.voter = peer → Holds node.hard g)
    (campaign : ∀ c, node.campaign = some c → c.candidate = peer ∧ Supported cluster.grants c) :
    Sound voters (cluster.update peer node) := by
  refine ⟨sound.consistent, ?_, sound.network, ?_, sound.winners⟩
  · intro g member
    by_cases atPeer : g.voter = peer
    · simpa [Cluster.update, atPeer] using held g member atPeer
    · simpa [Cluster.update, atPeer] using sound.durable g member
  · intro id c active
    by_cases atPeer : id = peer
    · subst id
      exact campaign c (by simpa [Cluster.update] using active)
    · exact sound.campaigns id c (by simpa [Cluster.update, atPeer] using active)

private theorem supported_cons {grants c} (g : Grant) (known : Supported grants c) :
    Supported (g :: grants) c := fun voter member => List.mem_cons_of_mem g (known voter member)

/-- Adding a grant needs a matching disk vote. Existing references to the
history still work because the old grants are all in the longer list. -/
private theorem sound_record {voters cluster g} (sound : Sound voters cluster)
    (term : g.term = (cluster.nodes g.voter).hard.term)
    (vote : (cluster.nodes g.voter).hard.votedFor = some g.candidate) :
    Sound voters { cluster with grants := g :: cluster.grants } := by
  refine ⟨merge_grant sound.consistent sound.durable term vote, ?_, ?_, ?_, ?_⟩
  · intro a member
    rcases List.mem_cons.mp member with rfl | old
    · exact Or.inr ⟨term, vote⟩
    · exact sound.durable a old
  · exact fun a member => List.mem_cons_of_mem g (sound.network a member)
  · intro peer c active
    obtain ⟨owner, known⟩ := sound.campaigns peer c active
    exact ⟨owner, supported_cons g known⟩
  · intro c member
    obtain ⟨won, known⟩ := sound.winners c member
    exact ⟨won, supported_cons g known⟩

/-- A campaign is backed by grants. It enters the winner history once its
votes also pass the quorum check. -/
private theorem sound_save {voters cluster peer node c} (sound : Sound voters cluster)
    (held : ∀ g ∈ cluster.grants, g.voter = peer → Holds node.hard g)
    (owner : c.candidate = peer) (known : Supported cluster.grants c) :
    Sound voters (cluster.saveCampaign voters peer node c) := by
  have updated := sound_update (node := { node with campaign := some c }) sound held (by
    intro other active
    cases Option.some.inj active
    exact ⟨owner, known⟩)

  refine ⟨updated.consistent, updated.durable, updated.network, updated.campaigns, ?_⟩
  intro winner member
  rw [Cluster.savedWinners] at member
  by_cases won : elected (.stable voters) c = true
  · simp only [won, ite_true, List.mem_cons] at member
    rcases member with rfl | old
    · exact ⟨won, known⟩
    · exact sound.winners winner old
  · exact sound.winners winner (by simpa [won] using member)

/-! ## Starting and counting votes -/

/-- A timeout moves the candidate to a later term with one durable self
vote. Its requests add no grant to the network. -/
private theorem sound_timeout {voters cluster peer hard c} (sound : Sound voters cluster)
    (started : startElection (cluster.nodes peer).hard (.stable voters) peer maxTerm = some (hard, c)) :
    Sound voters (cluster.start voters peer hard c) := by
  obtain ⟨raised, _, term, vote⟩ := startElection_raises_term _ _ _ _ _ _ started
  obtain ⟨owner, self⟩ := startElection_self_vote _ _ _ _ _ _ started

  -- A higher term puts all earlier grants from this candidate in the past.
  let updated := cluster.update peer { cluster.nodes peer with hard, campaign := none }
  have updatedSound : Sound voters updated := sound_update sound (by
    intro g member same
    have held := sound.durable g member
    rw [same] at held
    exact holds_later held (UInt64.le_of_lt raised) (fun _ eq _ => (UInt64.ne_of_lt raised eq).elim))
    (by simp)

  -- The only counted vote is the one this transition just wrote.
  let g : Grant := ⟨peer, c.term, peer⟩
  have recorded := sound_record (g := g) updatedSound
    (by simpa [updated, g, Cluster.update] using term) (by simpa [updated, g, Cluster.update] using vote)
  have campaigning := sound_save (c := c) (node := { cluster.nodes peer with hard, matchIndex := fun _ => 0 }) recorded (by
    intro other member same
    have held := recorded.durable other member
    simpa [updated, Cluster.update, same] using held) owner (by
    intro voter member
    have same : voter = peer := by simpa [self] using member
    subst voter
    simp [owner, g, updated, Cluster.update])

  refine ⟨campaigning.consistent, campaigning.durable, ?_, campaigning.campaigns, campaigning.winners⟩
  intro grant member
  rcases List.mem_append.mp member with new | old
  · obtain ⟨_, _, eq⟩ := List.mem_map.mp new
    cases eq
  · exact List.mem_cons_of_mem g (sound.network grant old)

/-- A request may advance the term. In every case it preserves the history,
and a positive reply comes from the newly written vote. -/
private theorem sound_request {voters cluster voter request} (sound : Sound voters cluster) :
    Sound voters (cluster.handleRequest voter request) := by
  let node := cluster.nodes voter
  let hard := (QuorumKit.step node.hard request).1
  let campaign := if hard.term = node.hard.term then node.campaign else none
  let matchIndex := if campaign.isSome then node.matchIndex else fun _ => 0
  let updated := cluster.update voter { node with hard, campaign, matchIndex }

  have saved : Sound voters updated := sound_update sound (by
    intro a member same
    have held := sound.durable a member
    rw [same] at held
    exact holds_later held (step_term_monotone _ _) (fun c sameTerm vote =>
      step_preserves_vote_in_term _ _ c vote sameTerm.symm)) (by
    intro c active
    change campaign = some c at active
    unfold campaign at active
    split at active
    · exact sound.campaigns voter c active
    · contradiction)

  change Sound voters (if (QuorumKit.step node.hard request).2 then
    updated.sendGrant ⟨voter, request.term, request.candidate⟩ else updated)
  split
  · rename_i granted
    obtain ⟨term, vote⟩ := step_grant_records_vote _ _ granted
    let g : Grant := ⟨voter, request.term, request.candidate⟩
    have logged := sound_record (g := g) saved (by simp [updated, g, Cluster.update, hard, term])
      (by simp [updated, g, Cluster.update, hard, vote])

    -- The new message is backed by the grant we just added. All older
    -- messages still refer to grants from the previous history.
    refine ⟨logged.consistent, logged.durable, ?_, logged.campaigns, logged.winners⟩
    intro a member
    simp only [Cluster.sendGrant, List.mem_cons, Message.grant.injEq] at member
    rcases member with rfl | old
    · exact List.mem_cons_self
    · exact List.mem_cons_of_mem g (saved.network a old)
  · exact saved

/-- A reply can add only its sender's vote. The campaign rule checks its term.
The destination of the message ties the grant to this candidate. -/
private theorem record_supported {voters grants c g} (known : Supported grants c)
    (received : g ∈ grants) (owner : c.candidate = g.candidate) :
    (recordGrant (.stable voters) c ⟨g.voter, g.term, g.term, true⟩).candidate = c.candidate ∧
      Supported grants (recordGrant (.stable voters) c ⟨g.voter, g.term, g.term, true⟩) := by
  unfold recordGrant
  split
  · rename_i counts
    refine ⟨rfl, ?_⟩
    intro voter member
    rcases List.mem_cons.mp member with rfl | old
    · cases g
      simp_all
    · exact known voter old
  · exact ⟨rfl, known⟩

/-! ## Induction over the cluster history -/

private theorem sound_step {voters before after} (sound : Sound voters before)
    (taken : StepFacts voters before after) : Sound voters after := by
  cases taken with
  | start _ _ _ started => exact sound_timeout sound started
  | vote _ _ _ => exact sound_request sound
  | grant grant campaign queued active _ =>
    -- Check the reply against the old history before letting it count.
    obtain ⟨owner, known⟩ := sound.campaigns grant.candidate campaign active
    obtain ⟨unchanged, supported⟩ := record_supported (voters := voters) known (sound.network grant queued) owner
    exact sound_save sound (fun g member same => by simpa [same] using sound.durable g member)
      (unchanged.trans owner) supported
  | propose peer _ node written =>
    -- A leader's command changes the tip and leaves the vote in place.
    obtain ⟨_, term, vote, campaign⟩ := Node.propose_writes_command written
    have updated := sound_update (node := node) (peer := peer) sound (by
      intro g member same
      simpa [Holds, term, vote, same] using sound.durable g member) (by
      intro c active
      exact sound.campaigns peer c (campaign.symm.trans active))
    exact ⟨updated.consistent, updated.durable, updated.network, updated.campaigns, updated.winners⟩
  | send _ _ _ _ _ _ _ _ _ =>
    -- The new message carries entries. The vote grants did not change.
    exact ⟨sound.consistent, sound.durable,
      fun g member => sound.network g (by simpa using member), sound.campaigns, sound.winners⟩
  | receive append _ =>
    -- A new leader term can end a campaign. Past grants still agree
    -- with the latest term and vote on disk.
    let node := before.nodes append.recipient
    obtain ⟨monotone, keeps⟩ := node.receiveAppend_preserves_vote append
    have updated := sound_update (peer := append.recipient) (node := node.receiveAppend append) sound (by
      intro g member same
      have held := sound.durable g member
      rw [same] at held
      exact holds_later held monotone (fun _ term vote => (keeps term.symm).trans vote)) (by
      intro c active
      exact sound.campaigns append.recipient c (node.receiveAppend_campaign append c active))
    refine ⟨updated.consistent, updated.durable, ?_, updated.campaigns, updated.winners⟩
    intro grant member
    apply sound.network grant
    unfold Cluster.handleAppend at member
    dsimp only at member
    split at member <;> simpa using member
  | matchReply append _ _ =>
    exact sound_update sound (fun g member same => by simpa [Node.recordMatch, same] using sound.durable g member)
      (sound.campaigns append.sender)
  | commit peer index _ _ =>
    have updated := sound_update (peer := peer) (node := { before.nodes peer with committed := index }) sound
      (fun g member same => by simpa [same] using sound.durable g member) (sound.campaigns peer)
    exact ⟨updated.consistent, updated.durable, updated.network, updated.campaigns, updated.winners⟩
  | drop slot =>
    -- Loss removes network messages and leaves the grant history alone.
    exact ⟨sound.consistent, sound.durable,
      fun g member => sound.network g (List.eraseIdx_sublist _ _ |>.subset member), sound.campaigns, sound.winners⟩
  | crash peer =>
    -- A crash clears the campaign. The same disk still backs past grants.
    exact sound_update sound (fun g member same => by simpa [Node.afterCrash, same] using sound.durable g member)
      (by simp [Node.afterCrash])
  | restart peer =>
    exact sound_update sound (fun g member same => by simpa [same] using sound.durable g member)
      (sound.campaigns peer)
  | unchanged => exact sound

/-- An interrupted append can move the replica to a higher term without
sending a reply. Its stopped campaign contributes no further votes. -/
private theorem sound_failed_append {voters before after slot disk} (sound : Sound voters before)
    (taken : failAppend before slot disk = some after) : Sound voters after := by
  obtain ⟨append, stopped, _, _, failed, rfl⟩ := failAppend_result taken
  obtain ⟨monotone, keeps⟩ := failed_append_preserves_vote failed
  refine sound_update sound ?_ ?_
  · intro grant member same
    have held := sound.durable grant member
    rw [same] at held
    exact holds_later held monotone (fun _ term vote => (keeps term.symm).trans vote)
  · simp [failed_append_ends_campaign failed]

private theorem reached_sound {voters cluster} (reached : StorageReached voters cluster) : Sound voters cluster := by
  induction reached with
  | initial => exact ⟨by simp [Consistent], by simp, by simp, by simp, by simp⟩
  | next _ _ taken ih => exact sound_step ih (step_facts taken)
  | appendFailure _ _ _ taken ih => exact sound_failed_append ih taken

/-- Any two grants by a voter in one term name the same candidate, even
when those grants were sent on opposite sides of a crash. -/
theorem StorageReached.one_candidate_per_vote {voters cluster} (reached : StorageReached voters cluster)
    (a b : Grant) (first : a ∈ cluster.grants) (second : b ∈ cluster.grants)
    (sameVoter : a.voter = b.voter) (sameTerm : a.term = b.term) : a.candidate = b.candidate :=
  (reached_sound reached).consistent a first b second sameVoter sameTerm

/-- A winner has a quorum and every vote it counted came from a grant. -/
theorem StorageReached.winning_campaign_has_grants {voters cluster} (reached : StorageReached voters cluster)
    (campaign : Campaign) (winner : campaign ∈ cluster.winners) :
    elected (.stable voters) campaign = true ∧ ∀ voter ∈ campaign.votes,
      (⟨voter, campaign.term, campaign.candidate⟩ : Grant) ∈ cluster.grants :=
  (reached_sound reached).winners campaign winner

theorem one_candidate_per_vote {voters cluster} (reached : Reached voters cluster)
    (a b : Grant) (first : a ∈ cluster.grants) (second : b ∈ cluster.grants)
    (sameVoter : a.voter = b.voter) (sameTerm : a.term = b.term) : a.candidate = b.candidate :=
  reached.with_storage.one_candidate_per_vote a b first second sameVoter sameTerm

theorem winning_campaign_has_grants {voters cluster} (reached : Reached voters cluster)
    (campaign : Campaign) (winner : campaign ∈ cluster.winners) :
    elected (.stable voters) campaign = true ∧ ∀ voter ∈ campaign.votes,
      (⟨voter, campaign.term, campaign.candidate⟩ : Grant) ∈ cluster.grants :=
  reached.with_storage.winning_campaign_has_grants campaign winner

/-- A voter that has sent a grant cannot still be in a lower term. -/
theorem StorageReached.grant_term_le_disk {voters cluster} (reached : StorageReached voters cluster) {grant : Grant}
    (member : grant ∈ cluster.grants) : grant.term ≤ (cluster.nodes grant.voter).hard.term := by
  rcases (reached_sound reached).durable grant member with older | ⟨same, _⟩
  · exact UInt64.le_of_lt older
  · exact UInt64.le_of_eq same

theorem grant_term_le_disk {voters cluster} (reached : Reached voters cluster) {grant : Grant}
    (member : grant ∈ cluster.grants) : grant.term ≤ (cluster.nodes grant.voter).hard.term :=
  reached.with_storage.grant_term_le_disk member

end QuorumKit.ClusterHistory
