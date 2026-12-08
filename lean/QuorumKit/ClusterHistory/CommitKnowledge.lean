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

end QuorumKit.ClusterHistory
