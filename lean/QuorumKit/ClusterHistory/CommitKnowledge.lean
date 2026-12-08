import QuorumKit.ClusterHistory.Commit

/-!
# Which commit a follower learned

A follower can learn a commit only through the part of a leader's log it
just matched. The advertised index was known at send time. Trace that
knowledge to the recorded leader commit, and check the same commands at
the receiving disk. A crash or interrupted append clears the known index.
After restart a follower can learn it again from an old request that
still passes the append checks.
-/

namespace QuorumKit.ClusterHistory

/-- The local commit index covers an initial part of a leader commit.
The replica knows every command in that part of the log. -/
def CommittedPrefix (commits : List CommitRecord) (index : Nat) (entries : List Entry) : Prop :=
  0 < index → ∃ record ∈ commits, index ≤ record.entries.length ∧ record.entries.take index <+: entries

private theorem CommittedPrefix.carry {commits index entries nextCommits nextIndex nextEntries}
    (known : CommittedPrefix commits index entries) (sub : commits ⊆ nextCommits) (same : nextIndex = index)
    (kept : nextEntries.take index = entries.take index) : CommittedPrefix nextCommits nextIndex nextEntries := by
  subst nextIndex
  intro positive
  obtain ⟨record, member, fits, covered⟩ := known positive
  have through := List.prefix_iff_eq_take.mp covered
  rw [List.length_take_of_le fits] at through
  refine ⟨record, sub member, fits, List.prefix_iff_eq_take.mpr ?_⟩
  rw [List.length_take_of_le fits, kept]
  exact through

/-- An append advertises a commit from the log it used at send time. -/
private def Advertised (voters : List Peer) (cluster : Cluster) (append : Append) : Prop :=
  ∃ sent, StorageReached voters sent ∧ StorageContinues voters sent cluster ∧
    (∃ prev count, (sent.nodes append.sender).makeAppend append.sender append.recipient prev count = some append) ∧
    CommittedPrefix cluster.commits append.request.leaderCommit (sent.nodes append.sender).entries

private structure KnowsCommits (voters : List Peer) (cluster : Cluster) : Prop where
  disk : ∀ peer, CommittedPrefix cluster.commits (cluster.nodes peer).committed (cluster.nodes peer).entries
  network : ∀ append, Message.append append ∈ cluster.network → Advertised voters cluster append

private theorem keep_update {cluster : Cluster} (known : ∀ peer,
    CommittedPrefix cluster.commits (cluster.nodes peer).committed (cluster.nodes peer).entries)
    {peer node} (changed : CommittedPrefix cluster.commits node.committed node.entries) (id : Peer) :
    CommittedPrefix (cluster.update peer node).commits ((cluster.update peer node).nodes id).committed
      ((cluster.update peer node).nodes id).entries := by
  by_cases same : id = peer
  · simpa [Cluster.update, same] using changed
  · simpa [Cluster.update, same] using known id

private theorem learn_commit {voters before append} (known : KnowsCommits voters before)
    (queued : Message.append append ∈ before.network) :
    CommittedPrefix before.commits ((before.nodes append.recipient).receiveAppend append).committed
      ((before.nodes append.recipient).receiveAppend append).entries := by
  let old := before.nodes append.recipient
  cases accepted : (old.planReceive append).2 with
  | none => simpa [old, Node.receiveAppend, show ((before.nodes append.recipient).planReceive append).2 = none from accepted]
              using known.disk append.recipient
  | some edit =>
    obtain ⟨index, samePrefix⟩ := Node.receiveAppend_committed accepted
    let matched := min append.request.leaderCommit append.through
    by_cases advances : old.committed < matched
    · have learned : (old.receiveAppend append).committed = matched := index.trans (Nat.max_eq_right (Nat.le_of_lt advances))
      rw [learned]
      intro positive
      obtain ⟨sent, reached, path, ⟨prev, count, made⟩, announced⟩ := known.network append queued
      obtain ⟨record, member, fits, covered⟩ := announced (Nat.lt_of_lt_of_le positive (Nat.min_le_left _ _))
      have within := Nat.le_trans (Nat.min_le_left append.request.leaderCommit append.through) fits
      have through := reached.accepted_append_matches_sent_log path made accepted
      have source := List.prefix_iff_eq_take.mp ((List.take_prefix_take_left
        (Nat.min_le_left append.request.leaderCommit append.through)).trans covered)
      rw [List.length_take_of_le within] at source
      exact ⟨record, member, within, source ▸ (List.take_prefix_take_left (Nat.min_le_right _ _)).trans through⟩
    · have same : (old.receiveAppend append).committed = old.committed := index.trans
        (Nat.max_eq_left (Nat.le_of_not_gt advances))
      exact (known.disk append.recipient).carry (List.Subset.refl _) same samePrefix

private theorem knows_step {voters before after action} (reached : StorageReached voters before)
    (known : KnowsCommits voters before) (taken : step voters before action = some after) : KnowsCommits voters after := by
  have facts := step_facts taken
  have sub := step_preserves_commit_history facts
  have carry (append : Append) (queued : Message.append append ∈ before.network) : Advertised voters after append := by
    obtain ⟨sent, earlier, path, made, announced⟩ := known.network append queued
    exact ⟨sent, earlier, .next path action taken, made, announced.carry sub rfl rfl⟩
  cases facts with
  | start peer hard c started =>
    refine ⟨?_, ?_⟩
    · intro id
      by_cases same : id = peer <;> simpa [Cluster.start, Cluster.saveCampaign, Cluster.update, same] using known.disk id
    · intro append queued
      rcases List.mem_append.mp queued with new | old
      · obtain ⟨_, _, impossible⟩ := List.mem_map.mp new
        cases impossible
      · exact carry append old
  | vote peer request queued =>
    refine ⟨?_, ?_⟩
    · intro id
      unfold Cluster.handleRequest
      dsimp only
      split <;> by_cases same : id = peer <;> simpa [Cluster.sendGrant, Cluster.update, same] using known.disk id
    · intro append member
      apply carry
      unfold Cluster.handleRequest at member
      dsimp only at member
      split at member <;> simpa [Cluster.sendGrant, Cluster.update] using member
  | grant grant c queued active pending =>
    exact ⟨keep_update known.disk (known.disk grant.candidate), carry⟩
  | propose peer command node wrote =>
    refine ⟨keep_update known.disk ?_, carry⟩
    rw [Node.propose_keeps_committed wrote, (Node.propose_writes_command wrote).1]
    intro positive
    obtain ⟨record, member, fits, covered⟩ := known.disk peer positive
    exact ⟨record, member, fits, covered.trans (List.prefix_append _ _)⟩
  | send sender recipient prev count append c active won made =>
    refine ⟨known.disk, ?_⟩
    intro packet member
    rcases List.mem_cons.mp member with same | old
    · cases same
      obtain ⟨owner, target, _, _, _⟩ := Node.makeAppend_source made
      exact ⟨before, reached, .next .here action taken,
        ⟨prev, count, by simpa only [owner, target] using made⟩,
        by rw [Node.makeAppend_advertises_commit made, owner]; exact known.disk sender⟩
    · exact carry packet old
  | receive append queued =>
    refine ⟨keep_update known.disk (learn_commit known queued), ?_⟩
    intro packet member
    apply carry
    unfold Cluster.handleAppend at member
    dsimp only at member
    split at member <;> simpa using member
  | matchReply append queued countable => exact ⟨keep_update known.disk (known.disk append.sender), carry⟩
  | commit peer index planned advanced =>
    refine ⟨?_, carry⟩
    intro id positive
    by_cases same : id = peer
    · subst id
      have fits := Node.planCommit_fits planned advanced
      exact ⟨_, List.mem_cons_self, by simp [Cluster.recordCommit, Cluster.update, List.length_take_of_le fits],
        by simpa [Cluster.recordCommit, Cluster.update, List.take_take] using List.take_prefix index (before.nodes peer).entries⟩
    · exact (known.disk id).carry sub (by simp [Cluster.recordCommit, Cluster.update, same])
        (by simp [Cluster.recordCommit, Cluster.update, same]) positive
  | drop slot => exact ⟨known.disk, fun append member => carry append ((List.eraseIdx_sublist _ _).subset member)⟩
  | crash peer => exact ⟨keep_update known.disk (by simp [CommittedPrefix, Node.afterCrash]), carry⟩
  | restart peer => exact ⟨keep_update known.disk (known.disk peer), carry⟩
  | unchanged => exact ⟨known.disk, carry⟩

private theorem knows_failed_append {voters before after slot disk} (known : KnowsCommits voters before)
    (taken : failAppend before slot disk = some after) : KnowsCommits voters after := by
  obtain ⟨append, stopped, _, _, failed, rfl⟩ := failAppend_result taken
  refine ⟨keep_update known.disk (by simp [CommittedPrefix, failed_append_forgets_commit failed]), ?_⟩
  intro packet member
  obtain ⟨sent, earlier, path, made, announced⟩ := known.network packet member
  exact ⟨sent, earlier, .appendFailure path slot disk taken, made, announced⟩

/-- Every positive commit index names an initial part of a recorded
leader commit, and the same commands are on the replica's disk. -/
theorem StorageReached.node_commit_has_prefix {voters cluster} (reached : StorageReached voters cluster) (peer : Peer) :
    CommittedPrefix cluster.commits (cluster.nodes peer).committed (cluster.nodes peer).entries := by
  have allKnown : KnowsCommits voters cluster := by
    clear peer
    induction reached with
    | initial => exact ⟨by simp [CommittedPrefix], by simp⟩
    | next prior _ taken ih => exact knows_step prior ih taken
    | appendFailure _ _ _ taken ih => exact knows_failed_append ih taken
  exact allKnown.disk peer

theorem node_commit_has_prefix {voters cluster} (reached : Reached voters cluster) (peer : Peer) :
    CommittedPrefix cluster.commits (cluster.nodes peer).committed (cluster.nodes peer).entries :=
  reached.with_storage.node_commit_has_prefix peer

private theorem live_commit_step {voters before after} {action : Action} (taken : step voters before action = some after)
    (peer : Peer) (steady : (before.nodes peer).hard.term = (after.nodes peer).hard.term)
    (active : ∃ campaign, (after.nodes peer).campaign = some campaign) :
    (∃ campaign, (before.nodes peer).campaign = some campaign) ∧ (before.nodes peer).committed ≤ (after.nodes peer).committed := by
  obtain ⟨campaign, live⟩ := active
  cases step_facts taken with
  | start candidate hard round started =>
    by_cases same : peer = candidate
    · subst candidate
      have term : (before.nodes peer).hard.term = hard.term := by
        simpa [Cluster.start, Cluster.saveCampaign, Cluster.update] using steady
      have raised := (startElection_raises_term _ _ _ _ _ _ started).1
      exact (UInt64.ne_of_lt raised term).elim
    · exact ⟨⟨campaign, by simpa [Cluster.start, Cluster.saveCampaign, Cluster.update, same] using live⟩,
        by simp [Cluster.start, Cluster.saveCampaign, Cluster.update, same]⟩
  | vote voter request queued =>
    unfold Cluster.handleRequest at live ⊢
    dsimp only at live ⊢
    by_cases same : peer = voter
    · subst voter
      split at live <;> simp [Cluster.sendGrant, Cluster.update] at live
      all_goals split <;> simp [Cluster.sendGrant, Cluster.update, live.2]
    · split at live <;> simp [Cluster.sendGrant, Cluster.update, same] at live
      all_goals split <;> simp [Cluster.sendGrant, Cluster.update, same, live]
  | grant grant round queued was pending =>
    by_cases same : peer = grant.candidate
    · subst peer
      exact ⟨⟨round, was⟩, by simp [Cluster.countGrant, Cluster.saveCampaign, Cluster.update]⟩
    · exact ⟨⟨campaign, by simpa [Cluster.countGrant, Cluster.saveCampaign, Cluster.update, same] using live⟩,
        by simp [Cluster.countGrant, Cluster.saveCampaign, Cluster.update, same]⟩
  | propose writer command next written =>
    by_cases same : peer = writer
    · subst writer
      refine ⟨⟨campaign, ?_⟩, ?_⟩
      · simpa [Cluster.recordProposal, Cluster.update, (Node.propose_writes_command written).2.2.2] using live
      · simp [Cluster.recordProposal, Cluster.update, Node.propose_keeps_committed written]
    · exact ⟨⟨campaign, by simpa [Cluster.recordProposal, Cluster.update, same] using live⟩,
        by simp [Cluster.recordProposal, Cluster.update, same]⟩
  | receive append queued =>
    by_cases same : peer = append.recipient
    · subst peer
      have kept := Node.receiveAppend_campaign _ _ campaign (by simpa [Cluster.handleAppend, Cluster.update] using live)
      refine ⟨⟨campaign, kept⟩, ?_⟩
      simp only [Cluster.handleAppend, Cluster.update, ite_true]
      cases planned : ((before.nodes append.recipient).planReceive append).2 with
      | none => simp [Node.receiveAppend, planned]
      | some edit => rw [(Node.receiveAppend_committed planned).1]; exact Nat.le_max_left _ _
    · exact ⟨⟨campaign, by simpa [Cluster.handleAppend, Cluster.update, same] using live⟩,
        by simp [Cluster.handleAppend, Cluster.update, same]⟩
  | matchReply append queued countable =>
    by_cases same : peer = append.sender <;>
      exact ⟨⟨campaign, by simpa [Cluster.update, Node.recordMatch, same] using live⟩,
        by simp [Cluster.update, Node.recordMatch, same]⟩
  | commit leader index planned advanced =>
    refine ⟨⟨campaign, ?_⟩, ?_⟩
    · by_cases same : peer = leader <;> simpa [Cluster.recordCommit, Cluster.update, same] using live
    · by_cases same : peer = leader
      · simpa [Cluster.recordCommit, Cluster.update, same] using Nat.le_of_lt advanced
      · simp [Cluster.recordCommit, Cluster.update, same]
  | crash stopped =>
    by_cases same : peer = stopped
    · simp [Cluster.update, Node.afterCrash, same] at live
    · exact ⟨⟨campaign, by simpa [Cluster.update, same] using live⟩, by simp [Cluster.update, same]⟩
  | restart started =>
    by_cases same : peer = started <;>
      exact ⟨⟨campaign, by simpa [Cluster.update, same] using live⟩, by simp [Cluster.update, same]⟩
  | send | drop | unchanged => exact ⟨⟨campaign, live⟩, Nat.le_refl _⟩

/-- If a campaign is still present in the same term, no crash or failed
append reset the local commit index during the interval. -/
theorem StorageContinues.commit_le_in_live_term {voters before after} (path : StorageContinues voters before after)
    (peer : Peer) (steady : (before.nodes peer).hard.term = (after.nodes peer).hard.term)
    (active : ∃ campaign, (after.nodes peer).campaign = some campaign) :
    (before.nodes peer).committed ≤ (after.nodes peer).committed := by
  induction path with
  | here => exact Nat.le_refl _
  | @next middle after prior action taken ih =>
    have last : (middle.nodes peer).hard.term = (after.nodes peer).hard.term :=
      UInt64.le_antisymm (StorageContinues.term_monotone (.next .here action taken) peer) (steady ▸ prior.term_monotone peer)
    have ⟨was, grew⟩ := live_commit_step taken peer last active
    exact Nat.le_trans (ih (steady.trans last.symm) was) grew
  | @appendFailure middle after prior slot disk taken ih =>
    have last : (middle.nodes peer).hard.term = (after.nodes peer).hard.term :=
      UInt64.le_antisymm (StorageContinues.term_monotone (voters := voters) (.appendFailure .here slot disk taken) peer)
        (steady ▸ prior.term_monotone peer)
    obtain ⟨append, stopped, _, _, failed, rfl⟩ := failAppend_result taken
    by_cases same : peer = append.recipient
    · simp [Cluster.update, same, failed_append_ends_campaign failed] at active
    · simpa [Cluster.update, same] using ih (steady.trans last.symm) (by simpa [Cluster.update, same] using active)

private theorem StorageReached.commit_was_recorded {voters cluster} (reached : StorageReached voters cluster)
    (record : CommitRecord) (member : record ∈ cluster.commits) :
    ∃ stored, StorageContinues voters stored cluster ∧ (stored.nodes record.leader).hard.term = record.term ∧
      (stored.nodes record.leader).committed = record.index := by
  induction reached with
  | initial => simp at member
  | @next before after prior action taken ih =>
    have later (old : record ∈ before.commits) :
        ∃ stored, StorageContinues voters stored after ∧ (stored.nodes record.leader).hard.term = record.term ∧
          (stored.nodes record.leader).committed = record.index := by
      obtain ⟨stored, path, term, index⟩ := ih old
      exact ⟨stored, StorageContinues.next path action taken, term, index⟩
    cases step_facts taken <;> try exact later member
    case vote peer request queued =>
      apply later
      unfold Cluster.handleRequest at member
      dsimp only at member
      split at member <;> exact member
    case commit peer index planned advanced =>
      rcases List.mem_cons.mp member with rfl | old
      · exact ⟨_, .here, by simp [Cluster.recordCommit, Cluster.update], by simp [Cluster.recordCommit, Cluster.update]⟩
      · exact later old
  | appendFailure prior slot disk taken ih =>
    obtain ⟨_, _, _, _, _, rfl⟩ := failAppend_result taken
    obtain ⟨stored, path, term, index⟩ := ih member
    exact ⟨stored, .appendFailure path slot disk taken, term, index⟩

/-- A leader with an active campaign still knows the commits it recorded
in that term. Reopen clears the campaign along with the commit index. -/
theorem StorageReached.recorded_index_le_live_commit {voters cluster} (reached : StorageReached voters cluster)
    (record : CommitRecord) (member : record ∈ cluster.commits)
    (term : (cluster.nodes record.leader).hard.term = record.term)
    (active : ∃ campaign, (cluster.nodes record.leader).campaign = some campaign) :
    record.index ≤ (cluster.nodes record.leader).committed := by
  obtain ⟨stored, path, oldTerm, oldCommit⟩ := reached.commit_was_recorded record member
  exact oldCommit ▸ path.commit_le_in_live_term record.leader (oldTerm.trans term.symm) active

end QuorumKit.ClusterHistory
