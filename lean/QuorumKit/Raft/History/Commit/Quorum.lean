import QuorumKit.Raft.History.Replication.DurableMatches

/-!
# Quorum commit

A leader can commit a prefix when a majority has written it through an
entry in the leader's own term. Older entries in that prefix commit at
the same time. The rule needs the exact commands those voters wrote,
including when a voter sent its reply and changed terms before delivery.
-/

namespace QuorumKit.Raft.History

private theorem Node.planCommit_has_quorum {node : Node} {voters peer index}
    (planned : node.planCommit voters peer = some index) (advanced : node.committed < index) :
    (∃ campaign, node.campaign = some campaign ∧ elected (.stable voters) campaign = true) ∧
      (∃ entry, node.entries[index - 1]? = some entry ∧ entry.term = node.hard.term) ∧
      replicated (.stable voters) (node.commitMatches peer) index = true := by
  unfold Node.planCommit at planned
  cases active : node.campaign <;> simp [active] at planned
  rename_i campaign
  obtain ⟨won, selected⟩ := planned
  let replica : ReplicaState := { hard := node.hard, role := .leader (.stable voters) campaign won }
  change commitAsLeader replica (node.commitMatches peer) node.committed node.indexedTerms = index at selected
  have membership : activeMembership replica = some ⟨0, .stable voters⟩ := rfl
  have moved := selected.symm ▸ advanced
  obtain ⟨current, configuration, localTerm, quorum⟩ := commitAsLeader_has_certificate _ _ _ _ moved
  cases Option.some.inj (configuration.symm.trans membership)
  rw [selected] at localTerm quorum

  -- The planner gets its index and term pairs from whole commands. Look
  -- up the same entry using the zero-based offset in the command list.
  obtain ⟨⟨entry, position⟩, member, same⟩ := List.mem_map.mp localTerm
  obtain ⟨rfl, term⟩ := Prod.mk.inj same
  exact ⟨⟨campaign, rfl, won⟩, ⟨entry, (List.mk_mem_zipIdx_iff_le_and_getElem?_sub.mp member).2, term⟩, quorum⟩

/-- A commit advance names an entry present in the leader's log. -/
theorem Node.planCommit_fits {node : Node} {voters peer index}
    (planned : node.planCommit voters peer = some index) (advanced : node.committed < index) :
    index ≤ node.entries.length := by
  -- The leader must point to an actual entry in its log. The lookup gives us a limit on how
  -- far commit can advance.
  obtain ⟨entry, present, _⟩ := (Node.planCommit_has_quorum planned advanced).2.1
  have fits := (List.getElem?_eq_some_iff.mp present).choose
  omega

/-- The prefix chosen in one leader step and the voter writes behind
that choice. Each voter can have written in a different earlier step. -/
structure QuorumCommitFrom (history : Cluster → Cluster → Prop) (voters : List Peer)
    (before : Cluster) (record : CommitRecord) : Prop where
  election : ∃ campaign, (before.nodes record.leader).campaign = some campaign ∧
    elected (.stable voters) campaign = true
  term : (before.nodes record.leader).hard.term = record.term
  positive : 0 < record.index
  chosen : record.entries = (before.nodes record.leader).entries.take record.index
  currentEntry : ∃ entry, (before.nodes record.leader).entries[record.index - 1]? = some entry ∧ entry.term = record.term
  quorum : replicated (.stable voters) ((before.nodes record.leader).commitMatches record.leader) record.index = true
  writes : ∀ voter, record.index ≤ (before.nodes record.leader).commitMatches record.leader voter →
    DurableMatchFrom history before record.leader voter record.index

abbrev QuorumCommit (voters : List Peer) :=
  QuorumCommitFrom (fun disk cluster => Reached voters disk ∧ Continues voters disk cluster) voters

abbrev StorageQuorumCommit (voters : List Peer) :=
  QuorumCommitFrom (fun disk cluster => StorageReached voters disk ∧ StorageContinues voters disk cluster) voters

/-- The score used for commit counts the leader's local write as well
as follower writes. A positive match through an index gives a durable
copy without needing to know the configuration that used it. -/
theorem commit_match_is_durable {history : Cluster → Cluster → Prop} {before : Cluster} {peer voter index}
    (localWrite : history before before) (sound : SoundMatches history before) (positive : 0 < index)
    (matched : index ≤ (before.nodes peer).commitMatches peer voter) :
    DurableMatchFrom history before peer voter index := by
  by_cases localReplica : voter = peer
  · subst voter
    -- The leader's own write needs no network reply.
    exact ⟨by simpa [Node.commitMatches] using matched, before, localWrite, rfl, List.take_prefix _ _⟩
  · simp [Node.commitMatches, localReplica] at matched
    exact (sound peer voter (Nat.lt_of_lt_of_le positive matched)).through matched

theorem StorageReached.commit_match_is_durable {voters before peer voter index} (reached : StorageReached voters before)
    (positive : 0 < index) (matched : index ≤ (before.nodes peer).commitMatches peer voter) :
    StorageMatch voters before peer voter index :=
  History.commit_match_is_durable ⟨reached, .here⟩ reached.counted_match_is_durable positive matched

private theorem advance_has_quorum {history : Cluster → Cluster → Prop} {voters before peer index}
    (localWrite : history before before) (sound : SoundMatches history before)
    (planned : (before.nodes peer).planCommit voters peer = some index)
    (advanced : (before.nodes peer).committed < index) :
    QuorumCommitFrom history voters before
      ⟨peer, (before.nodes peer).hard.term, index, (before.nodes peer).entries.take index⟩ := by
  obtain ⟨⟨campaign, active, won⟩, current, quorum⟩ := Node.planCommit_has_quorum planned advanced
  have positive := Nat.lt_of_le_of_lt (Nat.zero_le _) advanced
  exact ⟨⟨campaign, active, won⟩, rfl, positive, rfl, current, quorum,
    fun voter matched => commit_match_is_durable (voter := voter) localWrite sound positive matched⟩

private theorem commit_step {history : Cluster → Cluster → Prop} {voters before after}
    (localWrite : history before before) (sound : SoundMatches history before) (taken : StepFacts voters before after)
    (record : CommitRecord) (member : record ∈ after.commits) :
    record ∈ before.commits ∨ QuorumCommitFrom history voters before record := by
  cases taken <;> try exact Or.inl member
  case vote peer request _ =>
    left
    unfold Cluster.handleRequest at member
    dsimp only at member
    split at member <;> exact member
  case commit peer index planned advanced =>
    rcases List.mem_cons.mp member with rfl | prior
    · exact Or.inr (advance_has_quorum localWrite sound planned advanced)
    · exact Or.inl prior

/-- A record of a leader commit stays in the history after the leader
steps down and after replicas forget their known commit indexes. -/
theorem step_preserves_commit_history {voters before after} (facts : StepFacts voters before after) :
    before.commits ⊆ after.commits := by
  cases facts <;> try exact (fun _ h => h)
  case vote peer request _ =>
    unfold Cluster.handleRequest
    dsimp only
    split <;> exact (fun _ h => h)
  case commit peer index planned advanced => exact fun _ h => List.mem_cons_of_mem _ h

/-- Every leader commit in the history has a majority of durable writes
of the chosen prefix and ends at an entry from that leader's term. -/
theorem committed_prefix_has_quorum {voters cluster} (reached : Reached voters cluster)
    (record : CommitRecord) (member : record ∈ cluster.commits) :
    ∃ before, Reached voters before ∧ Continues voters before cluster ∧ QuorumCommit voters before record := by
  induction reached with
  | initial => simp at member
  | next prior action taken ih =>
    rcases commit_step (⟨prior, .here⟩ : Reached voters _ ∧ Continues voters _ _)
        (counted_match_is_durable prior) (step_facts taken) record member with older | new
    · obtain ⟨before, reached, later, certified⟩ := ih older
      exact ⟨before, reached, .next later action taken, certified⟩
    · exact ⟨_, prior, .next .here action taken, new⟩

/-- A commit after interrupted writes still names a quorum of successful
writes of the chosen prefix. A failed append cannot contribute a match. -/
theorem StorageReached.committed_prefix_has_quorum {voters cluster} (reached : StorageReached voters cluster)
    (record : CommitRecord) (member : record ∈ cluster.commits) :
    ∃ before, StorageReached voters before ∧ StorageContinues voters before cluster ∧
      StorageQuorumCommit voters before record := by
  induction reached with
  | initial => simp at member
  | next prior action taken ih =>
    rcases commit_step (⟨prior, .here⟩ : StorageReached voters _ ∧ StorageContinues voters _ _)
        prior.counted_match_is_durable (step_facts taken) record member with older | new
    · obtain ⟨before, known, later, certified⟩ := ih older
      exact ⟨before, known, .next later action taken, certified⟩
    · exact ⟨_, prior, .next .here action taken, new⟩
  | appendFailure _ slot disk taken ih =>
    obtain ⟨_, _, _, _, _, rfl⟩ := failAppend_result taken
    obtain ⟨before, known, later, certified⟩ := ih member
    exact ⟨before, known, .appendFailure later slot disk taken, certified⟩

end QuorumKit.Raft.History
