import QuorumKit.Raft.History.Commit.LeaderCompleteness
import QuorumKit.Specification.ReplicatedLog

/-!
# Leader commits agree on commands

In one term, commits pick prefixes of the same sequence of proposals.
Across terms, the higher-term leader already has the lower-term prefix.
Both arguments compare whole entries, including commands. The order in
which leaders record those commits does not matter.
-/

namespace QuorumKit.Raft.History

private theorem shared_log_prefixes {a b log : List Entry} (first : a <+: log) (second : b <+: log) :
    a <+: b ∨ b <+: a := by
  rcases Nat.le_total a.length b.length with size | size
  · exact Or.inl (List.prefix_of_prefix_length_le first second size)
  · exact Or.inr (List.prefix_of_prefix_length_le second first size)

private theorem commits_different_terms {voters cluster a b} (reached : StorageReached voters cluster)
    (first : a ∈ cluster.commits) (second : b ∈ cluster.commits) (terms : a.term < b.term) :
    a.entries <+: b.entries ∨ b.entries <+: a.entries := by
  obtain ⟨before, earlier, path, cert⟩ := reached.committed_prefix_has_quorum b second
  obtain ⟨campaign, active, won⟩ := cert.election
  have campaignTerm := (earlier.active_campaign_identity b.leader campaign active).2.1.trans cert.term
  have old := earlier.live_leader_completeness_along path a first b.leader campaign active won
    (campaignTerm.symm ▸ terms)
  have new : b.entries <+: (before.nodes b.leader).entries := cert.chosen.symm ▸ List.take_prefix _ _
  exact shared_log_prefixes old new

/-- The lower-term commit comes first in the log even when the higher-term
leader records its commit first. A lower-term disk cannot contain the
entry that ends the higher-term commit. -/
theorem StorageReached.commit_prefix_before_term {voters cluster a b} (reached : StorageReached voters cluster)
    (first : a ∈ cluster.commits) (second : b ∈ cluster.commits) (terms : a.term < b.term) : a.entries <+: b.entries := by
  rcases commits_different_terms reached first second terms with prior | reverse
  · exact prior
  · obtain ⟨storedA, reachedA, _, certA⟩ := reached.committed_prefix_has_quorum a first
    obtain ⟨storedB, reachedB, _, certB⟩ := reached.committed_prefix_has_quorum b second
    obtain ⟨entry, present, term⟩ := certB.currentEntry
    have within := (List.getElem?_eq_some_iff.mp present).choose
    have inB : entry ∈ b.entries := by
      rw [certB.chosen]
      apply List.mem_of_getElem? (i := b.index - 1)
      rw [List.getElem?_take_of_lt (by have := certB.positive; omega), present]

    -- Suppose the earlier leader's log already contained the later commit. Look up the
    -- entry that ended that commit and check its term against the earlier disk.
    have inA := reverse.subset inB
    rw [certA.chosen] at inA
    have disk := (reachedA.disk_terms a.leader).past entry ((List.take_prefix _ _).subset inA)
    exact (UInt64.not_lt.mpr (term ▸ certA.term ▸ disk) terms).elim

/-- Every pair of recorded commits chooses comparable prefixes. Any
index covered by both therefore names the same command. -/
theorem StorageReached.commit_prefixes_comparable {voters cluster} (reached : StorageReached voters cluster)
    (a b : CommitRecord) (first : a ∈ cluster.commits) (second : b ∈ cluster.commits) :
    a.entries <+: b.entries ∨ b.entries <+: a.entries := by
  by_cases ordered : a.term < b.term
  · exact commits_different_terms reached first second ordered
  by_cases reverse : b.term < a.term
  · exact (commits_different_terms reached second first reverse).symm

  have same := UInt64.le_antisymm (UInt64.not_lt.mp reverse) (UInt64.not_lt.mp ordered)
  obtain ⟨beforeA, reachedA, pathA, certA⟩ := reached.committed_prefix_has_quorum a first
  obtain ⟨beforeB, reachedB, pathB, certB⟩ := reached.committed_prefix_has_quorum b second
  obtain ⟨writeA, wroteA, termA, chosenA⟩ := QuorumCommitFrom.original_proposal certA reachedA
  obtain ⟨writeB, wroteB, termB, chosenB⟩ := QuorumCommitFrom.original_proposal certB reachedB
  rw [← chosenA, ← chosenB]
  have term := termA.trans (same.trans termB.symm)
  have historyA := pathA.proposal_stays_in_history wroteA
  have historyB := pathB.proposal_stays_in_history wroteB
  rcases Nat.le_total writeA.prior.length writeB.prior.length with older | older
  · exact Or.inl (reached.proposals_same_term_prefix writeA writeB historyA historyB term older)
  · exact Or.inr (reached.proposals_same_term_prefix writeB writeA historyB historyA term.symm older)

theorem commit_prefixes_comparable {voters cluster} (reached : Reached voters cluster)
    (a b : CommitRecord) (first : a ∈ cluster.commits) (second : b ∈ cluster.commits) :
    a.entries <+: b.entries ∨ b.entries <+: a.entries :=
  reached.with_storage.commit_prefixes_comparable a b first second

/-- Project the commit records onto the logs a reader could compare.
Each entry carries both the term and the command. -/
theorem StorageReached.committed_prefix_agreement {voters cluster}
    (reached : StorageReached voters cluster) :
    Specification.PrefixAgreement (cluster.commits.map CommitRecord.entries) := by
  intro left first right second
  obtain ⟨a, storedA, rfl⟩ := List.mem_map.mp first
  obtain ⟨b, storedB, rfl⟩ := List.mem_map.mp second
  exact reached.commit_prefixes_comparable a b storedA storedB

/-- Two leaders cannot commit different commands at the same index,
even if they record their commits in reverse term order. -/
theorem StorageReached.committed_commands_agree {voters cluster} (reached : StorageReached voters cluster)
    (a b : CommitRecord) (first : a ∈ cluster.commits) (second : b ∈ cluster.commits)
    {offset : Nat} {x y : Entry} (atA : a.entries[offset]? = some x) (atB : b.entries[offset]? = some y) : x = y := by
  exact reached.committed_prefix_agreement.entries_agree
    (List.mem_map_of_mem first) (List.mem_map_of_mem second) atA atB

theorem committed_commands_agree {voters cluster} (reached : Reached voters cluster)
    (a b : CommitRecord) (first : a ∈ cluster.commits) (second : b ∈ cluster.commits)
    {offset : Nat} {x y : Entry} (atA : a.entries[offset]? = some x) (atB : b.entries[offset]? = some y) : x = y :=
  reached.with_storage.committed_commands_agree a b first second atA atB

/-- Pick the longest sequence the cluster has recorded as committed. This
reads proof history only. Individual replicas may know a shorter prefix. -/
def committedEntries : List CommitRecord → List Entry
  | [] => []
  | record :: earlier =>
    if (committedEntries earlier).length ≤ record.entries.length then record.entries else committedEntries earlier

theorem committedEntries_source (commits : List CommitRecord) :
    committedEntries commits = [] ∨ ∃ record ∈ commits, committedEntries commits = record.entries := by
  induction commits with
  | nil => exact Or.inl rfl
  | cons record earlier ih =>
    unfold committedEntries
    split
    · exact Or.inr ⟨record, List.mem_cons_self, rfl⟩
    · rcases ih with empty | ⟨previous, member, same⟩
      · exact Or.inl empty
      · exact Or.inr ⟨previous, List.mem_cons_of_mem _ member, same⟩

theorem committedEntries_length {commits : List CommitRecord} {record : CommitRecord}
    (member : record ∈ commits) : record.entries.length ≤ (committedEntries commits).length := by
  induction commits with
  | nil => simp at member
  | cons head tail ih =>
    rcases List.mem_cons.mp member with rfl | found
    · unfold committedEntries
      split <;> omega
    · have length := ih found
      unfold committedEntries
      split <;> omega

/-- Every recorded commit is a prefix of the longest recorded commit. -/
theorem StorageReached.commit_prefix_of_entries {voters cluster} (reached : StorageReached voters cluster)
    {record : CommitRecord} (member : record ∈ cluster.commits) :
    record.entries <+: committedEntries cluster.commits := by
  -- A longest recorded prefix covers this record's length. Comparability then tells us
  -- which way the prefix goes.
  have length := committedEntries_length member
  rcases committedEntries_source cluster.commits with empty | ⟨source, logged, same⟩
  · rw [empty] at length ⊢
    have nil : record.entries = [] := List.length_eq_zero_iff.mp (by simpa using length)
    simp [nil]
  · rw [same] at length ⊢
    rcases reached.commit_prefixes_comparable record source member logged with first | second
    · exact first
    · simpa only [second.eq_of_length_le length] using List.prefix_rfl (l := record.entries)

/-- Keeping past commit records preserves the whole committed sequence.
New records may extend it or describe an earlier prefix. -/
theorem StorageReached.committedEntries_extend {voters cluster} (reached : StorageReached voters cluster)
    {earlier : List CommitRecord} (kept : earlier ⊆ cluster.commits) :
    committedEntries earlier <+: committedEntries cluster.commits := by
  rcases committedEntries_source earlier with empty | ⟨record, member, same⟩
  · simp [empty]
  · rw [same]
    exact reached.commit_prefix_of_entries (kept member)

private theorem commit_entry_origin {voters cluster} (reached : StorageReached voters cluster)
    {record : CommitRecord} (member : record ∈ cluster.commits) {offset : Nat} {entry : Entry}
    (present : record.entries[offset]? = some entry) : PrefixOrigin cluster.proposals record.entries offset entry := by
  obtain ⟨before, prior, path, commit⟩ := reached.committed_prefix_has_quorum record member
  have fits := (List.getElem?_eq_some_iff.mp present).choose
  rw [commit.chosen, List.length_take] at fits
  rw [commit.chosen, List.getElem?_take_of_lt (Nat.lt_min.mp fits).1] at present
  obtain ⟨write, wrote, index, command, beforeWrite⟩ := prior.replica_prefix_was_proposed record.leader offset entry present
  refine ⟨write, path.proposal_stays_in_history wrote, index, command, ?_⟩
  rwa [commit.chosen, List.take_take, Nat.min_eq_left (Nat.lt_min.mp fits).1]

/-- A committed entry and the commands through it come from one original
proposal. The commit record keeps that prefix after the writer restarts. -/
theorem StorageReached.committed_prefix_was_proposed {voters cluster} (reached : StorageReached voters cluster)
    {offset : Nat} {entry : Entry} (present : (committedEntries cluster.commits)[offset]? = some entry) :
    PrefixOrigin cluster.proposals (committedEntries cluster.commits) offset entry := by
  rcases committedEntries_source cluster.commits with empty | ⟨record, member, same⟩
  · simp [empty] at present
  · rw [same] at present ⊢
    exact commit_entry_origin reached member present

/-- Every slot in the cluster sequence comes from an original proposal.
This includes entries that were first committed under a later leader. -/
theorem StorageReached.committed_entry_was_proposed {voters cluster} (reached : StorageReached voters cluster)
    {offset : Nat} {entry : Entry} (present : (committedEntries cluster.commits)[offset]? = some entry) :
    Issued cluster.proposals offset entry := by
  obtain ⟨write, wrote, index, command, _⟩ := reached.committed_prefix_was_proposed present
  exact ⟨write, wrote, index, command⟩

end QuorumKit.Raft.History
