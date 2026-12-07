import QuorumKit.ElectionHistory.Leadership

/-!
# One original write per term and index

One leader orders commands in a term. It writes each new command after
its current tip. Could it lose the entry and write another command at
that index in the same term? To receive a log edit the replica must give
up its campaign. To become leader again it must start a new campaign,
which raises its term. This lets the history keep track of which indexes
the current leader has already used.
-/

namespace QuorumKit.ElectionHistory

/-- A step that leaves a campaign in the same term cannot move the tip
backwards. The campaign also had to exist before the step. -/
private structure Progress (old next : Node) : Prop where
  term : old.hard.term ≤ next.hard.term
  campaign : next.hard.term = old.hard.term → ∀ c, next.campaign = some c →
    old.campaign.isSome = true ∧ old.entries.length ≤ next.entries.length

private theorem progress_same (node : Node) : Progress node node := by
  refine ⟨UInt64.le_refl _, ?_⟩
  intro _ _ active
  simp [active]

private theorem progress_update {cluster : Cluster} {peer node} (changed : Progress (cluster.nodes peer) node) (id : Peer) :
    Progress (cluster.nodes id) ((cluster.update peer node).nodes id) := by
  by_cases atPeer : id = peer
  · subst id
    simpa [Cluster.update] using changed
  · simpa [Cluster.update, atPeer] using progress_same (cluster.nodes id)

private theorem progress_step {voters before after} (facts : StepFacts voters before after) (id : Peer) :
    Progress (before.nodes id) (after.nodes id) := by
  cases facts with
  | start peer hard c started =>
    -- Even a candidate with no replies must start in a higher term.
    obtain ⟨raised, _, _, _⟩ := startElection_raises_term _ _ _ _ _ _ started
    by_cases atPeer : id = peer
    · subst id
      have later : Progress (before.nodes peer) { before.nodes peer with hard, campaign := some c } :=
        ⟨UInt64.le_of_lt raised, fun same => (UInt64.ne_of_lt raised same.symm).elim⟩
      simpa [Cluster.start, Cluster.saveCampaign, Cluster.update] using later
    · simpa [Cluster.start, Cluster.saveCampaign, Cluster.update, atPeer] using progress_same (before.nodes id)
  | vote peer request _ =>
    -- A vote never changes log entries. The campaign stays only when the
    -- hard state still has the campaign's term.
    unfold Cluster.handleRequest
    dsimp only
    split <;> apply progress_update <;> refine ⟨step_term_monotone _ _, ?_⟩
    all_goals
      intro _ c active
      simp at active
      simp [active]
  | grant grant c _ active _ =>
    apply progress_update
    exact ⟨UInt64.le_refl _, by simp [active]⟩
  | propose peer _ next written =>
    obtain ⟨entries, term, _, campaign⟩ := Node.propose_writes_command written
    apply progress_update
    refine ⟨by simp [term], ?_⟩
    intro _ _ active
    simp [← campaign, active, entries]
  | receive append _ =>
    apply progress_update
    let node := before.nodes append.recipient
    refine ⟨(node.receiveAppend_preserves_vote append).1, ?_⟩
    intro _ c active
    have campaign := node.receiveAppend_campaign append c active
    have kept := (node.receiveAppend_campaign_keeps_log append c active).2
    change node.campaign.isSome = true ∧ node.entries.length ≤ (node.receiveAppend append).entries.length
    simp [campaign, kept]
  | crash _ =>
    apply progress_update
    exact ⟨UInt64.le_refl _, by simp⟩
  | restart peer =>
    apply progress_update
    refine ⟨UInt64.le_refl _, ?_⟩
    intro _ c active
    change (before.nodes peer).campaign = some c at active
    exact ⟨by simp [active], Nat.le_refl _⟩
  | send _ _ _ _ _ _ _ _ _ | drop _ | unchanged => exact progress_same _

/-- An earlier writer can use a fresh term. If it can write in the same
term, it has gone past the index it used for this proposal. -/
private def Past (node : Node) (write : Proposal) : Prop :=
  write.entry.term ≤ node.hard.term ∧ (write.entry.term = node.hard.term →
    node.campaign.isSome = true → write.prior.length < node.entries.length)

private theorem past_grows {old next : Node} {write : Proposal} (known : Past old write)
    (progress : Progress old next) : Past next write := by
  refine ⟨UInt64.le_trans known.1 progress.term, ?_⟩
  intro sameTerm active
  -- If the old proposal and the new tip have the same term, the term did
  -- not move between them. Use the live campaign proof from the old tip.
  have atOld : write.entry.term = old.hard.term :=
    UInt64.le_antisymm known.1 (sameTerm ▸ progress.term)
  have steady : next.hard.term = old.hard.term := sameTerm.symm.trans atOld
  obtain ⟨c, campaign⟩ := Option.isSome_iff_exists.mp active
  obtain ⟨was, grew⟩ := progress.campaign steady c campaign
  exact Nat.lt_of_lt_of_le (known.2 atOld was) grew

private theorem past_recorded {voters} {before : Cluster} {peer command next}
    (written : (before.nodes peer).propose voters command = some next) :
    Past next ⟨peer, (before.nodes peer).entries, ⟨(before.nodes peer).hard.term, command⟩⟩ := by
  obtain ⟨entries, term, _, _⟩ := Node.propose_writes_command written
  simp [Past, entries, term]

private structure Indexed (cluster : Cluster) : Prop where
  past : ∀ write ∈ cluster.proposals, Past (cluster.nodes write.leader) write
  unique : ∀ a ∈ cluster.proposals, ∀ b ∈ cluster.proposals,
    a.entry.term = b.entry.term → a.prior.length = b.prior.length → a = b

private theorem indexed_step {voters before after} (known : Indexed before) (reached : Reached voters after)
    (facts : StepFacts voters before after) : Indexed after := by
  have carry := fun write member => past_grows (known.past write member) (progress_step facts write.leader)
  cases facts <;> try exact ⟨carry, known.unique⟩
  case propose peer command next written =>
    let new : Proposal := { leader := peer, prior := (before.nodes peer).entries,
                            entry := ⟨(before.nodes peer).hard.term, command⟩ }
    have olderAtOtherIndex : ∀ old ∈ before.proposals,
        old.entry.term = new.entry.term → old.prior.length ≠ new.prior.length := by
      intro old member sameTerm
      -- Use election safety to identify the writer. The previous tip of
      -- this same live campaign has already used the older index.
      have sameWriter := proposals_same_term_same_writer reached old new (List.mem_cons_of_mem new member)
        List.mem_cons_self sameTerm
      have past := known.past old member
      change old.leader = peer at sameWriter
      rw [sameWriter] at past
      obtain ⟨_, active, _⟩ := Node.propose_uses_quorum written
      exact Nat.ne_of_lt (past.2 sameTerm (by simp [active]))

    refine ⟨?_, ?_⟩
    · intro write member
      rcases List.mem_cons.mp member with rfl | prior
      · simpa [Cluster.recordProposal, Cluster.update] using past_recorded written
      · exact carry write prior
    · intro a first b second sameTerm sameIndex
      rcases List.mem_cons.mp first with rfl | olderA <;> rcases List.mem_cons.mp second with rfl | olderB
      · rfl
      · exact (olderAtOtherIndex b olderB sameTerm.symm sameIndex.symm).elim
      · exact (olderAtOtherIndex a olderA sameTerm sameIndex).elim
      · exact known.unique a olderA b olderB sameTerm sameIndex
  case vote voter request _ =>
    have unchanged : (before.handleRequest voter request).proposals = before.proposals := by
      unfold Cluster.handleRequest
      dsimp only
      split <;> rfl
    exact ⟨fun write member => carry write (unchanged ▸ member), unchanged.symm ▸ known.unique⟩

private theorem reached_indexed {voters cluster} (reached : Reached voters cluster) : Indexed cluster := by
  induction reached with
  | initial => exact ⟨by simp, by simp⟩
  | next prior action taken ih => exact indexed_step ih (.next prior action taken) (step_facts taken)

/-- A term and log index identify at most one original write in the
history. The write includes the full prefix as it was when the leader
first added the entry. -/
theorem proposals_same_term_index {voters cluster} (reached : Reached voters cluster)
    (a b : Proposal) (first : a ∈ cluster.proposals) (second : b ∈ cluster.proposals)
    (sameTerm : a.entry.term = b.entry.term) (sameIndex : a.prior.length = b.prior.length) : a = b :=
  (reached_indexed reached).unique a first b second sameTerm sameIndex

/-- If two replicas have the same term at one index, they have the same
command there. The full log matching property also needs prefix agreement
through that index. -/
theorem same_term_index_same_entry {voters cluster} (reached : Reached voters cluster)
    (a b : Peer) (offset : Nat) (x y : Entry)
    (first : (cluster.nodes a).entries[offset]? = some x)
    (second : (cluster.nodes b).entries[offset]? = some y) (sameTerm : x.term = y.term) : x = y := by
  obtain ⟨p, memberP, indexP, entryP⟩ := replica_entry_was_proposed reached a offset x first
  obtain ⟨q, memberQ, indexQ, entryQ⟩ := replica_entry_was_proposed reached b offset y second
  have same := proposals_same_term_index reached p q memberP memberQ
    (congrArg Entry.term entryP |>.trans (sameTerm.trans (congrArg Entry.term entryQ).symm))
    (indexP.trans indexQ.symm)
  exact entryP.symm.trans ((congrArg Proposal.entry same).trans entryQ)

end QuorumKit.ElectionHistory
