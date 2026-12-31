import QuorumKit.SegmentedLog.History.Active

/-!
# Which ACK lets Alice print the seventh receipt?

Let C fall one record behind A and B. A duplicate from B and an ACK
from the previous segment should both leave the count at six.
-/

namespace HistoryTests.Active
open QuorumKit.SegmentedLog

private def segment : Segment := ⟨17, 2, 9, 24, 1, [1, 2, 3]⟩
private def earlier : Segment := { segment with generation := 8 }
private def start : Writer segment Nat := { issued := List.range 7 }
private def before := ((start.hear ⟨segment, 1, 7⟩).hear ⟨segment, 2, 7⟩).hear ⟨segment, 3, 6⟩

example : before.committed = 6 := by decide
example : (before.hear ⟨segment, 2, 7⟩).committed = 6 := by decide
example : (before.hear ⟨segment, 3, 5⟩).committed = 6 := by decide
example : (before.hear ⟨segment, 3, 8⟩).committed = 6 := by decide
example : (before.hear ⟨earlier, 3, 7⟩).committed = 6 := by decide
example : (before.hear ⟨segment, 4, 7⟩).committed = 6 := by decide
example : (before.hear ⟨segment, 3, 7⟩).committed = 7 := by decide

private def disk : Disk segment 3 Nat := { saved := List.range 6 }
private def frame : Frame Nat := ⟨segment, 6, 6⟩
private def staged : Disk segment 3 Nat := { disk with pending := [6] }

example : (before.append 2 7).isNone := by decide
example : (before.append 1 7).map Prod.snd = some ⟨segment, 7, 7⟩ := by decide
example : disk.stage 1 frame = some staged := by decide
example : disk.stage 2 frame = none := by decide
example : disk.stage 1 { frame with segment := earlier } = none := by decide
example : disk.stage 1 { frame with index := 7 } = none := by decide
example : staged.stage 1 frame = none := by decide
example : staged.flush.stage 1 frame = none := by decide
example : staged.recover = disk := by decide
example : (before.hear staged.ack).committed = 6 := by decide
example : (before.hear staged.flush.recover.ack).committed = 7 := by decide

-- Queue three frames and let the first two reach disk together. The ACK
-- names the next missing index even if the third write is in flight.
private def batch : Disk segment 3 Nat := { disk with pending := [6, 7, 8] }
private def partialSave := batch.flushBatch 2

example : (staged.stage 1 ⟨segment, 7, 7⟩).bind (·.stage 1 ⟨segment, 8, 8⟩) = some batch := by decide
example : batch.stage 1 ⟨segment, 10, 10⟩ = none := by decide
example : partialSave.ack.count = 8 ∧ partialSave.pending = [8] := by decide
example : partialSave.recover.saved = List.range 8 := by decide
example : partialSave.stage 1 ⟨segment, 8, 8⟩ = none := by decide
example : partialSave.recover.stage 1 ⟨segment, 8, 8⟩ = some partialSave := by decide
example : partialSave.flush.saved = List.range 9 := by decide

end HistoryTests.Active
