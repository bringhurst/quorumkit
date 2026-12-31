import QuorumKit.SegmentedLog.History.Seal

/-!
# Can C report seven before sending an ACK for it?

Stage record seven and ask C to close. Compare the same request after
a restart. A lost queue changes the answer. A saved fence survives.
-/

namespace HistoryTests.Seal
open QuorumKit.SegmentedLog

private def segment : Segment := ⟨17, 2, 9, 24, 1, [1, 2, 3]⟩
private def old : Segment := { segment with generation := 8 }
private def staged : Disk segment 3 Nat := { saved := List.range 6, pending := [6] }
private def long : Report Nat := ⟨segment, 3, List.range 7⟩
private def short : Report Nat := ⟨segment, 3, List.range 6⟩
private def closed : Disk segment 3 Nat := { saved := long.records, fenced := true }

example : staged.freeze segment = some (closed, long) := by decide
example : staged.freeze old = none := by decide
example : (staged.recover.freeze segment).map Prod.snd = some short := by decide
example : closed.recover.stage 1 ⟨segment, 7, 7⟩ = none := by decide
example : closed.recover.freeze segment = some (closed, long) := by decide

example : choose segment ([] : List (Report Nat)) = none := by decide
example : choose segment [short] = some (List.range 6) := by decide
example : choose segment [long] = some (List.range 7) := by decide
example : choose segment [long, short] = none := by decide
example : choose segment [{ long with sender := 1 }, short] = some (List.range 6) := by decide
example : choose segment [short, { long with sender := 2 }] = some (List.range 6) := by decide
example : choose segment [{ short with segment := old }] = none := by decide
example : choose segment [{ short with sender := 4 }] = none := by decide

-- The last two records disagree beyond the first disk's prefix.
example : choose segment [short, { long with sender := 1 }, ⟨segment, 2, short.records ++ [77]⟩] = none := by
  decide

-- Dropping one rule at a time gives two different failures.
private def behind : Writer segment Nat :=
  { issued := long.records, counts := fun peer => if peer = 3 then 6 else 7 }
private def twoOfThree := min (behind.counts 1) (behind.counts 2)

example : choose segment [short] = some short.records ∧ short.records.length < twoOfThree ∧
    behind.committed = short.records.length := by decide

-- Report before fencing. Let C finish and send its seventh ACK.
example : staged.ack.count = short.records.length ∧
    short.records.length < (behind.hear staged.flush.ack).committed := by decide

-- Follow a real send through the proof. The ACK arrives after the seal.
private def one : Segment := ⟨1, 0, 1, 0, 1, [1]⟩
private def first : Frame Nat := ⟨one, 0, 7⟩
private def saved : Disk one 1 Nat := { saved := [7], fenced := true }
private def report : Report Nat := ⟨one, 1, [7]⟩

example : History.Run [7] saved [saved.ack] [report] := by
  have stagedOne : History.Run [7] ({ pending := [7] } : Disk one 1 Nat) [] [] :=
    .stage (sender := 1) (frame := first) .start rfl (by decide)

  have stopped : History.Run [7] saved [] [report] :=
    .freeze (request := one) stagedOne (by decide)
  exact stopped.restart.ack

-- An ACK can wait in the network while the second frame vanishes.
-- The first frame stays on disk through both the crash and the seal.
example : History.Run [7, 8] saved [saved.ack] [report] := by
  have stagedOne : History.Run [7, 8] ({ pending := [7] } : Disk one 1 Nat) [] [] :=
    .stage (sender := 1) (frame := first) .start rfl (by decide)
  have stagedTwo : History.Run [7, 8] ({ pending := [7, 8] } : Disk one 1 Nat) [] [] :=
    .stage (sender := 1) (frame := ⟨one, 1, 8⟩) stagedOne rfl (by decide)

  exact .freeze (request := one) (stagedTwo.batch 1).ack.restart (by decide)

end HistoryTests.Seal
