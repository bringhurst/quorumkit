import QuorumKit.Raft.History.Model.LogTransitions

/-!
# Commit learned from an append

A follower learns the sender's commit through the part of the log it
matched. Keep the argument about which commands matched separate from
the edit and the index it returns.
-/

namespace QuorumKit.Raft.History

/-- The local commit index covers an initial part of a leader commit.
The replica knows every command in that part of the log. -/
def CommittedPrefix (commits : List CommitRecord) (index : Nat) (entries : List Entry) : Prop :=
  0 < index → ∃ record ∈ commits, index ≤ record.entries.length ∧ record.entries.take index <+: entries

theorem CommittedPrefix.carry {commits index entries nextCommits nextIndex nextEntries}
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

theorem CommittedPrefix.extend {commits index entries more} (known : CommittedPrefix commits index entries)
    (kept : entries <+: more) : CommittedPrefix commits index more := by
  intro positive
  obtain ⟨record, member, fits, covered⟩ := known positive
  exact ⟨record, member, fits, covered.trans kept⟩

/-- The receiver can learn that part of the advertised prefix that the
accepted batch covers. A missing or older edit does not move commit. -/
theorem Node.receiveAppend_knows_commit {node : Node} {commits : List CommitRecord} {append : Append} {sender : List Entry}
    (known : CommittedPrefix commits node.committed node.entries)
    (advertised : CommittedPrefix commits append.request.leaderCommit sender)
    (covered : ∀ edit, (node.planReceive append).2 = some edit → sender.take append.through <+: (node.receiveAppend append).entries) :
    CommittedPrefix commits (node.receiveAppend append).committed (node.receiveAppend append).entries := by
  cases accepted : (node.planReceive append).2 with
  | none => simpa [Node.receiveAppend, accepted] using known
  | some edit =>
    obtain ⟨index, samePrefix⟩ := Node.receiveAppend_committed accepted

    -- Even if the leader has committed farther, this batch proves a match only through its
    -- last position.
    let matched := min append.request.leaderCommit append.through
    by_cases advances : node.committed < matched
    · have learned : (node.receiveAppend append).committed = matched := index.trans (Nat.max_eq_right (Nat.le_of_lt advances))
      rw [learned]
      intro positive
      have advertisedIndex := Nat.min_le_left append.request.leaderCommit append.through
      obtain ⟨record, member, fits, source⟩ := advertised (Nat.lt_of_lt_of_le positive advertisedIndex)
      have within := Nat.le_trans advertisedIndex fits
      have same := List.prefix_iff_eq_take.mp ((List.take_prefix_take_left advertisedIndex).trans source)
      rw [List.length_take_of_le within] at same
      exact ⟨record, member, within, same ▸ (List.take_prefix_take_left (Nat.min_le_right _ _)).trans (covered edit accepted)⟩
    · have same : (node.receiveAppend append).committed = node.committed := index.trans
        (Nat.max_eq_left (Nat.le_of_not_gt advances))
      exact known.carry (List.Subset.refl _) same samePrefix

end QuorumKit.Raft.History
