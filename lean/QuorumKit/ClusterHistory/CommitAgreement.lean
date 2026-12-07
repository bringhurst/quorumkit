import QuorumKit.ClusterHistory.LeaderCompleteness

/-!
# Leader commits agree on commands

In one term, commits pick prefixes of the same sequence of proposals.
Across terms, the higher-term leader already has the lower-term prefix.
Both arguments compare whole entries, including commands. The order in
which leaders record those commits does not matter.
-/

namespace QuorumKit.ClusterHistory

private theorem shared_log_prefixes {a b log : List Entry} (first : a <+: log) (second : b <+: log) :
    a <+: b ∨ b <+: a := by
  rcases Nat.le_total a.length b.length with size | size
  · exact Or.inl (List.prefix_of_prefix_length_le first second size)
  · exact Or.inr (List.prefix_of_prefix_length_le second first size)

private theorem commits_different_terms {voters cluster a b} (reached : Reached voters cluster)
    (first : a ∈ cluster.commits) (second : b ∈ cluster.commits) (terms : a.term < b.term) :
    a.entries <+: b.entries ∨ b.entries <+: a.entries := by
  obtain ⟨before, earlier, path, cert⟩ := committed_prefix_has_quorum reached b second
  obtain ⟨campaign, active, won⟩ := cert.election
  have campaignTerm := (active_campaign_identity earlier b.leader campaign active).2.1.trans cert.term
  have old := live_leader_completeness_along earlier path a first b.leader campaign active won
    (campaignTerm.symm ▸ terms)
  have new : b.entries <+: (before.nodes b.leader).entries := cert.chosen.symm ▸ List.take_prefix _ _
  exact shared_log_prefixes old new

/-- Every pair of recorded commits chooses comparable prefixes. Any
index covered by both therefore names the same command. -/
theorem commit_prefixes_comparable {voters cluster} (reached : Reached voters cluster)
    (a b : CommitRecord) (first : a ∈ cluster.commits) (second : b ∈ cluster.commits) :
    a.entries <+: b.entries ∨ b.entries <+: a.entries := by
  by_cases ordered : a.term < b.term
  · exact commits_different_terms reached first second ordered
  by_cases reverse : b.term < a.term
  · exact (commits_different_terms reached second first reverse).symm

  have same := UInt64.le_antisymm (UInt64.not_lt.mp reverse) (UInt64.not_lt.mp ordered)
  obtain ⟨beforeA, reachedA, pathA, certA⟩ := committed_prefix_has_quorum reached a first
  obtain ⟨beforeB, reachedB, pathB, certB⟩ := committed_prefix_has_quorum reached b second
  obtain ⟨writeA, wroteA, termA, chosenA⟩ := certA.original_proposal reachedA
  obtain ⟨writeB, wroteB, termB, chosenB⟩ := certB.original_proposal reachedB
  rw [← chosenA, ← chosenB]
  have term := termA.trans (same.trans termB.symm)
  have historyA := proposal_stays_in_history pathA wroteA
  have historyB := proposal_stays_in_history pathB wroteB
  rcases Nat.le_total writeA.prior.length writeB.prior.length with older | older
  · exact Or.inl (proposals_same_term_prefix reached writeA writeB historyA historyB term older)
  · exact Or.inr (proposals_same_term_prefix reached writeB writeA historyB historyA term.symm older)

private theorem matching_prefix_entries {a b : List Entry} {offset : Nat} {x y : Entry}
    (shared : a <+: b) (first : a[offset]? = some x) (second : b[offset]? = some y) : x = y := by
  have fits := (List.getElem?_eq_some_iff.mp first).choose
  obtain ⟨suffix, split⟩ := shared
  rw [← split, List.getElem?_append_left fits, first] at second
  exact Option.some.inj second

/-- Two leaders cannot commit different commands at the same index,
even if they record their commits in reverse term order. -/
theorem committed_commands_agree {voters cluster} (reached : Reached voters cluster)
    (a b : CommitRecord) (first : a ∈ cluster.commits) (second : b ∈ cluster.commits)
    {offset : Nat} {x y : Entry} (atA : a.entries[offset]? = some x) (atB : b.entries[offset]? = some y) : x = y := by
  rcases commit_prefixes_comparable reached a b first second with before | after
  · exact matching_prefix_entries before atA atB
  · exact (matching_prefix_entries after atB atA).symm

end QuorumKit.ClusterHistory
