import QuorumKit.SegmentedLog.History.Inventory
import QuorumKit.Specification.AppendResults

/-!
# Where can Bob read a charge after the roll?

Use the writer's count at issue. Any later seal or verified copy that
covers that count has the charge at its original offset. The delivery
time of the reply plays no part in the argument.
-/

namespace QuorumKit.SegmentedLog.History
open Specification.AppendResults

variable {Value : Type} {segment : Segment} {writer : Writer segment Value}
  {offset : Nat} {record : Value} {records : List Value}

theorem all_copies_saved (valid : segment.valid) (promised : offset < writer.committed) :
    Issued offset segment.copies writer.counts := by
  exact ((committed_iff (writerState := writer) valid (offset + 1)).mp promised).2

/-- Use `survives` for a seal and `after_repair` for a replacement. -/
theorem read_committed_record (promised : offset < writer.committed)
    (recorded : writer.issued[offset]? = some record)
    (covers : writer.issued.take writer.committed <+: records) :
    Sealed offset records.length ∧ Matches offset record records := by
  -- The writer saved the result while this offset was inside its committed prefix.
  have present : (writer.issued.take writer.committed)[offset]? = some record := by
    simp [promised, recorded]
  have fits := (List.getElem?_eq_some_iff.mp present).choose

  refine ⟨Nat.lt_of_lt_of_le fits covers.length_le, ?_⟩
  intro actual read
  -- A later seal can add a suffix. It cannot change a byte at that offset.
  obtain ⟨suffix, rfl⟩ := covers
  rw [List.getElem?_append_left fits, present] at read
  exact (Option.some.inj read).symm

end QuorumKit.SegmentedLog.History
