import QuorumKit.HistoryChecks.Proofs.AppendResults
import QuorumKit.HistoryChecks.Recording

/-!
# What does the checker establish about an append?

Use the ACKs available at commitment. Later flushes cannot make up for
a missing ACK. Compare request IDs and positions over the entire saved
history. A read after expiration still counts offsets from the origin.
-/

namespace QuorumKit.HistoryChecks.AppendTrace
open AppendResults Specification.AppendResults

/-- The checker counts a duplicate once. Each copy has its own maximum
in the ACK tape, even if it is also the writer. -/
theorem commit_iff (s : State) (batch : Batch) (number count : Nat) (valid : (evidence s batch).valid) :
    commit s batch number count = .ok { s with phase := .committed batch.item } ↔
      number = s.active.number ∧ count = (evidence s batch).offset + 1 ∧
      Issued (evidence s batch).offset s.active.copies (evidence s batch).durable := by
  have covered := issue_iff (evidence s batch) valid rfl
  change _ ↔ Issued _ s.active.copies _ at covered
  rw [← covered]
  unfold commit
  split
  · rename_i wrong
    simp only [reduceCtorEq, false_iff]
    rintro ⟨rfl, rfl, _⟩
    simp at wrong
  · rename_i same
    simp only [not_or, Decidable.not_not] at same
    cases checkIssue (evidence s batch) <;> simp [same.1, same.2]

/-- `finish` also checks the last saved result if its reply went missing.
The two implications cover both replaying an ID and reusing a position. -/
theorem finish_iff (s : State) : finish s = .ok () ↔ s.phase = .idle ∧
    ∀ first ∈ s.records, ∀ second ∈ s.records,
      Consistent first.request second.request first.position second.position first.value second.value := by
  rw [← conflict_iff]
  cases state : s.phase <;> simp [finish, state]

/-- A successful fresh read fixes the whole expected page. Each subsequent
`record` row consumes one entry, and `finish` rejects a page cut short. -/
theorem fresh_slice {s next : State} {log offset count size : Nat}
    (ok : fresh s log offset count size = .ok next) :
    log = s.log ∧ s.start ≤ offset ∧ offset ≤ s.records.length ∧
    size = min count (s.records.length - offset) ∧
    ∀ i < size, (s.records.drop offset |>.take count)[i]? = s.records[offset + i]? := by
  unfold fresh at ok
  split at ok <;> try contradiction
  rename_i live
  dsimp only at ok
  split at ok <;> try contradiction
  rename_i length
  simp only [not_or, Decidable.not_not, Nat.not_lt] at live
  simp only [Decidable.not_not, List.length_take, List.length_drop] at length

  refine ⟨live.1, live.2.1, live.2.2, length.symm, fun i fits => ?_⟩
  -- `size` cannot exceed `count`, even for a short last page.
  rw [List.getElem?_take_of_lt (by omega), List.getElem?_drop]

end QuorumKit.HistoryChecks.AppendTrace
