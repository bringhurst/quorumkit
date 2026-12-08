import QuorumKit.ClusterHistory.Log.Leadership

/-!
# One original write per term and index

One leader orders commands in a term. It writes each new command after
its current tip. Could it lose the entry and write another command at
that index in the same term? To receive a log edit the replica must give
up its campaign. To become leader again it must start a new campaign,
which raises its term. This lets the history keep track of which indexes
the current leader has already used.
-/

namespace QuorumKit.ClusterHistory

/-- A step that leaves a campaign in the same term keeps the old log
as a prefix. The campaign also had to exist before the step. -/
private structure Progress (old next : Node) : Prop where
  term : old.hard.term ≤ next.hard.term
  campaign : next.hard.term = old.hard.term → ∀ c, next.campaign = some c →
    old.campaign.isSome = true ∧ old.entries <+: next.entries

private theorem progress_same (node : Node) : Progress node node := by
  refine ⟨UInt64.le_refl _, ?_⟩
  intro _ _ active
  exact ⟨by simp [active], List.prefix_refl _⟩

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
      have later : Progress (before.nodes peer) { before.nodes peer with hard, campaign := some c, matchIndex := fun _ => 0 } :=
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
      exact ⟨by simp [active], List.prefix_refl _⟩
  | grant grant c _ active _ =>
    apply progress_update
    exact ⟨UInt64.le_refl _, fun _ _ _ => ⟨by simp [active], List.prefix_refl _⟩⟩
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
    change node.campaign.isSome = true ∧ node.entries <+: (node.receiveAppend append).entries
    simp [campaign, kept]
  | matchReply append _ _ =>
    apply progress_update
    refine ⟨UInt64.le_refl _, ?_⟩
    intro _ c active
    change (before.nodes append.sender).campaign = some c at active
    exact ⟨by simp [active], List.prefix_refl _⟩
  | crash _ =>
    apply progress_update
    exact ⟨UInt64.le_refl _, by simp [Node.afterCrash]⟩
  | commit peer _ _ _ | restart peer =>
    apply progress_update
    refine ⟨UInt64.le_refl _, ?_⟩
    intro _ c active
    change (before.nodes peer).campaign = some c at active
    exact ⟨by simp [active], List.prefix_refl _⟩
  | send _ _ _ _ _ _ _ _ _ | drop _ | unchanged => exact progress_same _

private theorem progress_failed_append {node stopped : Node} {append : Append} {disk : AppendDisk}
    (failed : node.afterFailedAppend append disk = some stopped) : Progress node stopped :=
  ⟨(failed_append_preserves_vote failed).1, by simp [failed_append_ends_campaign failed]⟩

private theorem Progress.trans {a b c : Node} (first : Progress a b) (second : Progress b c) : Progress a c := by
  refine ⟨UInt64.le_trans first.term second.term, ?_⟩
  intro same campaign active
  -- Equal endpoint terms force each intermediate term to be the same.
  have middle : b.hard.term = a.hard.term := UInt64.le_antisymm (same ▸ second.term) first.term
  obtain ⟨live, forward⟩ := second.campaign (same.trans middle.symm) campaign active
  obtain ⟨priorCampaign, priorLive⟩ := Option.isSome_iff_exists.mp live
  obtain ⟨was, grew⟩ := first.campaign middle priorCampaign priorLive
  exact ⟨was, grew.trans forward⟩

private theorem progress_continues {voters before after} (later : StorageContinues voters before after) (peer : Peer) :
    Progress (before.nodes peer) (after.nodes peer) := by
  induction later with
  | here => exact progress_same _
  | next _ _ step ih => exact ih.trans (progress_step (step_facts step) peer)
  | appendFailure _ _ _ taken ih =>
    obtain ⟨_, _, _, _, failed, rfl⟩ := failAppend_result taken
    exact ih.trans (progress_update (progress_failed_append failed) peer)

/-- A replica's durable term never goes backwards, including on reopen. -/
theorem StorageContinues.term_monotone {voters before after} (later : StorageContinues voters before after)
    (peer : Peer) : (before.nodes peer).hard.term ≤ (after.nodes peer).hard.term :=
  (progress_continues later peer).term

theorem term_monotone {voters before after} (later : Continues voters before after) (peer : Peer) :
    (before.nodes peer).hard.term ≤ (after.nodes peer).hard.term := later.with_storage.term_monotone peer

/-- If a campaign is still active in the same term, the replica has kept
its old log and might have added new entries. In particular, a leader
that sent an append in this term still has the entries it sent. -/
theorem StorageContinues.campaign_grows_prefix {voters before after} (later : StorageContinues voters before after)
    (peer : Peer)
    (steady : (after.nodes peer).hard.term = (before.nodes peer).hard.term)
    (active : (after.nodes peer).campaign.isSome = true) :
    (before.nodes peer).campaign.isSome = true ∧ (before.nodes peer).entries <+: (after.nodes peer).entries := by
  obtain ⟨campaign, live⟩ := Option.isSome_iff_exists.mp active
  exact (progress_continues later peer).campaign steady campaign live

theorem campaign_grows_prefix {voters before after} (later : Continues voters before after) (peer : Peer)
    (steady : (after.nodes peer).hard.term = (before.nodes peer).hard.term)
    (active : (after.nodes peer).campaign.isSome = true) :
    (before.nodes peer).campaign.isSome = true ∧ (before.nodes peer).entries <+: (after.nodes peer).entries :=
  later.with_storage.campaign_grows_prefix peer steady active

/-- A writer that is still leading in the proposal's term has the
whole prefix it wrote. Its next command must extend that prefix. -/
private def Past (node : Node) (write : Proposal) : Prop :=
  write.entry.term ≤ node.hard.term ∧ (write.entry.term = node.hard.term →
    node.campaign.isSome = true → write.prior ++ [write.entry] <+: node.entries)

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
  exact (known.2 atOld was).trans grew

private theorem past_recorded {voters} {before : Cluster} {peer command next}
    (written : (before.nodes peer).propose voters command = some next) :
    Past next ⟨peer, (before.nodes peer).entries, ⟨(before.nodes peer).hard.term, command⟩⟩ := by
  obtain ⟨entries, term, _, _⟩ := Node.propose_writes_command written
  simp [Past, entries, term]

private structure Indexed (cluster : Cluster) : Prop where
  past : ∀ write ∈ cluster.proposals, Past (cluster.nodes write.leader) write
  prefixes : ∀ a ∈ cluster.proposals, ∀ b ∈ cluster.proposals, a.entry.term = b.entry.term →
    a.prior.length ≤ b.prior.length → a.prior ++ [a.entry] <+: b.prior ++ [b.entry]

private theorem indexed_step {voters before after} (known : Indexed before) (reached : StorageReached voters after)
    (facts : StepFacts voters before after) : Indexed after := by
  have carry := fun write member => past_grows (known.past write member) (progress_step facts write.leader)
  cases facts <;> try exact ⟨carry, known.prefixes⟩
  case propose peer command next written =>
    let new : Proposal := { leader := peer, prior := (before.nodes peer).entries,
                            entry := ⟨(before.nodes peer).hard.term, command⟩ }
    have writtenPrefix : ∀ old ∈ before.proposals, old.entry.term = new.entry.term →
        old.prior ++ [old.entry] <+: new.prior := by
      intro old member sameTerm
      -- Election safety identifies the writer. The live campaign can
      -- only have extended the log since the earlier proposal.
      have sameWriter := reached.proposals_same_term_same_writer old new (List.mem_cons_of_mem new member)
        List.mem_cons_self sameTerm
      have past := known.past old member
      change old.leader = peer at sameWriter
      rw [sameWriter] at past
      obtain ⟨_, active, _⟩ := Node.propose_uses_quorum written
      exact past.2 sameTerm (by simp [active])

    refine ⟨?_, ?_⟩
    · intro write member
      rcases List.mem_cons.mp member with rfl | prior
      · simpa [Cluster.recordProposal, Cluster.update] using past_recorded written
      · exact carry write prior
    · intro a first b second sameTerm positions
      rcases List.mem_cons.mp first with rfl | olderA <;> rcases List.mem_cons.mp second with rfl | olderB
      · exact List.prefix_refl _
      · have shorter := (writtenPrefix b olderB sameTerm.symm).length_le
        simp [new] at shorter positions
        omega
      · exact (writtenPrefix a olderA sameTerm).trans (List.prefix_append _ _)
      · exact known.prefixes a olderA b olderB sameTerm positions
  case vote voter request _ =>
    have unchanged : (before.handleRequest voter request).proposals = before.proposals := by
      unfold Cluster.handleRequest
      dsimp only
      split <;> rfl
    exact ⟨fun write member => carry write (unchanged ▸ member), unchanged.symm ▸ known.prefixes⟩

private theorem reached_indexed {voters cluster} (reached : StorageReached voters cluster) : Indexed cluster := by
  induction reached with
  | initial => exact ⟨by simp, by simp⟩
  | next prior action taken ih => exact indexed_step ih (.next prior action taken) (step_facts taken)
  | appendFailure _ _ _ taken ih =>
    obtain ⟨_, _, _, _, failed, rfl⟩ := failAppend_result taken
    exact ⟨fun write member => past_grows (ih.past write member)
      (progress_update (progress_failed_append failed) write.leader), ih.prefixes⟩

/-- A live campaign extends each of its earlier writes. Two proposals
from one term have the same prefix through the earlier index. -/
theorem StorageReached.proposals_same_term_prefix {voters cluster} (reached : StorageReached voters cluster)
    (a b : Proposal) (first : a ∈ cluster.proposals) (second : b ∈ cluster.proposals)
    (sameTerm : a.entry.term = b.entry.term) (ordered : a.prior.length ≤ b.prior.length) :
    a.prior ++ [a.entry] <+: b.prior ++ [b.entry] :=
  (reached_indexed reached).prefixes a first b second sameTerm ordered

/-- A term and log index identify at most one original write in the
history. At equal indexes the two prefixes have equal lengths. -/
theorem StorageReached.proposals_same_term_index {voters cluster} (reached : StorageReached voters cluster)
    (a b : Proposal) (first : a ∈ cluster.proposals) (second : b ∈ cluster.proposals)
    (sameTerm : a.entry.term = b.entry.term) (sameIndex : a.prior.length = b.prior.length) : a = b := by
  have covers := reached.proposals_same_term_prefix a b first second sameTerm (Nat.le_of_eq sameIndex)
  have sameLog := covers.eq_of_length (by simp [sameIndex])
  obtain ⟨prior, entry⟩ := List.append_inj' sameLog (by simp)
  have leader := reached.proposals_same_term_same_writer a b first second sameTerm
  cases a
  cases b
  simp_all

/-- An earlier write is still on disk while the original campaign is
active in that term. -/
theorem StorageReached.proposal_prefix_at_live_campaign {voters cluster} (reached : StorageReached voters cluster)
    (write : Proposal) (member : write ∈ cluster.proposals)
    (sameTerm : write.entry.term = (cluster.nodes write.leader).hard.term)
    (active : (cluster.nodes write.leader).campaign.isSome = true) :
    write.prior ++ [write.entry] <+: (cluster.nodes write.leader).entries :=
  ((reached_indexed reached).past write member).2 sameTerm active

theorem proposals_same_term_prefix {voters cluster} (reached : Reached voters cluster)
    (a b : Proposal) (first : a ∈ cluster.proposals) (second : b ∈ cluster.proposals)
    (sameTerm : a.entry.term = b.entry.term) (ordered : a.prior.length ≤ b.prior.length) :
    a.prior ++ [a.entry] <+: b.prior ++ [b.entry] :=
  reached.with_storage.proposals_same_term_prefix a b first second sameTerm ordered

theorem proposals_same_term_index {voters cluster} (reached : Reached voters cluster)
    (a b : Proposal) (first : a ∈ cluster.proposals) (second : b ∈ cluster.proposals)
    (sameTerm : a.entry.term = b.entry.term) (sameIndex : a.prior.length = b.prior.length) : a = b :=
  reached.with_storage.proposals_same_term_index a b first second sameTerm sameIndex

theorem proposal_prefix_at_live_campaign {voters cluster} (reached : Reached voters cluster)
    (write : Proposal) (member : write ∈ cluster.proposals)
    (sameTerm : write.entry.term = (cluster.nodes write.leader).hard.term)
    (active : (cluster.nodes write.leader).campaign.isSome = true) :
    write.prior ++ [write.entry] <+: (cluster.nodes write.leader).entries :=
  reached.with_storage.proposal_prefix_at_live_campaign write member sameTerm active

/-- Old proposals remain in the proof history after their commands leave
an individual disk. This history is not read by the protocol. -/
theorem StorageContinues.proposal_stays_in_history {voters before after} (later : StorageContinues voters before after)
    {write : Proposal} (member : write ∈ before.proposals) : write ∈ after.proposals := by
  induction later with
  | here => exact member
  | next prior _ taken ih =>
    have facts := step_facts taken
    cases facts <;> try exact ih
    case vote peer request _ =>
      unfold Cluster.handleRequest
      dsimp only
      split <;> exact ih
    case propose peer command next written => exact List.mem_cons_of_mem _ ih
  | appendFailure _ _ _ taken ih =>
    obtain ⟨_, _, _, _, _, rfl⟩ := failAppend_result taken
    exact ih

theorem proposal_stays_in_history {voters before after} (later : Continues voters before after)
    {write : Proposal} (member : write ∈ before.proposals) : write ∈ after.proposals :=
  later.with_storage.proposal_stays_in_history member

private def ProposalSource (voters : List Peer) (atWrite : Cluster) (write : Proposal) : Prop :=
  (atWrite.nodes write.leader).hard.term = write.entry.term ∧
  (∃ c, (atWrite.nodes write.leader).campaign = some c ∧ elected (.stable voters) c = true) ∧
  (atWrite.nodes write.leader).entries = write.prior

private theorem proposal_source_step {voters before after} (taken : StepFacts voters before after) {write : Proposal}
    (member : write ∈ after.proposals) : write ∈ before.proposals ∨ ProposalSource voters before write := by
  cases taken <;> try exact Or.inl member
  case vote peer request _ =>
    unfold Cluster.handleRequest at member
    dsimp only at member
    split at member <;> exact Or.inl member
  case propose peer command next written =>
    rcases List.mem_cons.mp member with rfl | old
    · exact Or.inr ⟨rfl, Node.propose_uses_quorum written, rfl⟩
    · exact Or.inl old

/-- A proposal that first appears along this path names the log and the
active campaign in the step just before its write. -/
theorem proposal_follows_write {voters before after} (later : Continues voters before after)
    {write : Proposal} (new : write ∉ before.proposals) (member : write ∈ after.proposals) :
    ∃ atWrite, Continues voters before atWrite ∧ Continues voters atWrite after ∧
      (atWrite.nodes write.leader).hard.term = write.entry.term ∧
      (∃ c, (atWrite.nodes write.leader).campaign = some c ∧ elected (.stable voters) c = true) ∧
      (atWrite.nodes write.leader).entries = write.prior := by
  induction later with
  | here => exact (new member).elim
  | next path action taken ih =>
    rcases proposal_source_step (step_facts taken) member with older | source
    · obtain ⟨atWrite, earlier, later, origin⟩ := ih older
      exact ⟨atWrite, earlier, .next later action taken, origin⟩
    · exact ⟨_, path, .next .here action taken, source⟩

theorem StorageContinues.proposal_follows_write {voters before after} (later : StorageContinues voters before after)
    {write : Proposal} (new : write ∉ before.proposals) (member : write ∈ after.proposals) :
    ∃ atWrite, StorageContinues voters before atWrite ∧ StorageContinues voters atWrite after ∧
      (atWrite.nodes write.leader).hard.term = write.entry.term ∧
      (∃ c, (atWrite.nodes write.leader).campaign = some c ∧ elected (.stable voters) c = true) ∧
      (atWrite.nodes write.leader).entries = write.prior := by
  induction later with
  | here => exact (new member).elim
  | next path action taken ih =>
    rcases proposal_source_step (step_facts taken) member with older | source
    · obtain ⟨atWrite, earlier, later, origin⟩ := ih older
      exact ⟨atWrite, earlier, .next later action taken, origin⟩
    · exact ⟨_, path, .next .here action taken, source⟩
  | appendFailure _ slot disk taken ih =>
    obtain ⟨_, _, _, _, _, rfl⟩ := failAppend_result taken
    obtain ⟨atWrite, earlier, later, origin⟩ := ih member
    exact ⟨atWrite, earlier, .appendFailure later slot disk taken, origin⟩

end QuorumKit.ClusterHistory
