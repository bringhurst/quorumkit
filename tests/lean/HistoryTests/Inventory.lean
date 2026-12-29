import QuorumKit.SegmentedLog.History.Inventory

/-!
# Can a late reply from A erase D at A's old address?

A, B and C held two records. Move A's copy to D. The old response
names A and an earlier revision. Neither can authorize a delete on D.
-/

namespace HistoryTests.Inventory
open QuorumKit.SegmentedLog

private def segment : Segment := ⟨17, 2, 9, 24, 1, [1, 2, 3]⟩
private def records := [7, 8]
private def start : Archive segment Nat := { records := records }
private def added : Archive segment Nat := { start with revision := 1, copies := [4, 1, 2, 3] }
private def moved : Archive segment Nat := { added with revision := 2, copies := [4, 2, 3], retired := [1] }

private def atDisk (revision id : Nat) : Inventory Nat := ⟨segment, revision, id, records⟩
private def long : Inventory Nat := ⟨segment, 0, 3, [7, 8, 9]⟩
private def short : Inventory Nat := ⟨segment, 0, 2, [7]⟩
private def wrong : Inventory Nat := ⟨segment, 0, 4, [7, 0]⟩
private def remaining (rev : Nat) := [4, 2, 3].map (atDisk rev)

example : (Entry.active : Entry Nat).archive segment = none := by decide
example : (Entry.closing : Entry Nat).archive segment = none := by decide
example : (Entry.sealed records none).archive segment = some start := by decide

example : start.inspect 2 none = .unknown := by decide
example : start.inspect 2 (some long) = .unknown := by decide
example : start.inspect 2 (some short) = .short := by decide
example : start.inspect 3 (some long) = .excess := by decide
example : start.inspect 1 (some { wrong with copy := 1 }) = .conflict := by decide
example : start.trim 3 long = some records := by decide
example : start.trim 3 { long with saved := [7, 0, 9] } = none := by decide
example : start.repair 2 short long = some records := by decide
example : start.repair 2 short short = none := by decide
example : start.repair 2 short { long with segment.generation := 8 } = none := by decide

-- A length check alone admits D with the wrong record at position 25.
example : wrong.saved.length = start.records.length ∧ wrong.saved[1]? ≠ records[1]? := by decide
example : start.publish 4 wrong = none := by decide
example : start.publish 4 { wrong with saved := [7] } = none := by decide
example : start.publish 4 (atDisk 0 4) = some added := by decide
example : start.retire 1 (remaining 0) = none := by decide
example : added.retire 1 (remaining 0) = none := by decide
example : added.retire 1 [atDisk 1 4, atDisk 1 4, atDisk 1 2] = none := by decide
example : added.retire 1 (remaining 1) = some moved := by decide

example : moved.inspect 4 (some (atDisk 0 1)) = .unknown := by decide
example : moved.inspect 4 (some (atDisk 2 4)) = .ready := by decide
example : moved.trim 3 long = none := by decide
example : moved.fetch (atDisk 2 4) = some records := by decide
example : moved.publish 1 (atDisk 2 1) = none := by decide
example : moved.canErase 1 (atDisk 2 1) (remaining 2) := by decide
example : ¬ moved.canErase 1 (atDisk 0 1) (remaining 2) := by decide
example : ¬ moved.canErase 4 (atDisk 2 1) (remaining 2) := by decide
example : ¬ moved.canErase 1 (atDisk 2 1) (remaining 1) := by decide
example : ¬ moved.canErase 1 (atDisk 2 1) [] := by decide

end HistoryTests.Inventory
