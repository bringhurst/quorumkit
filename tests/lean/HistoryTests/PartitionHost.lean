import QuorumKit.SegmentedLog.History.Append

/-!
# Did the archive apply Alice's correction before it lost power?

Start with file 1042 open. Deliver the correction and cut power on either
side of its disk completion. After sync the archive can answer the retry
without receiving the packet or the application callback a second time.
-/

namespace HistoryTests.PartitionHost
open QuorumKit.SegmentedLog QuorumKit.SegmentedLog.Snapshot QuorumKit.SegmentedLog.Host
open QuorumKit.SegmentedLog.Batch (Record)

private def segment : Segment := ⟨7, 0, 1, 0, 1, [1, 2, 3]⟩
private def first : Record := ⟨41, [41], segment.address 0⟩
private def change : Record := ⟨42, [42, 0, 255], segment.address 1⟩
private def initial : State := ⟨1, ⟨segment, segment, [first]⟩, false⟩
private def corrected : State := ⟨2, ⟨segment, segment, [change, first]⟩, false⟩
private def command : Command := ⟨2, .append segment 1 change⟩
private def stop : Command := ⟨3, .stop segment⟩

private def disk : Store := ⟨⟨⟨1, segment, segment, false, 1, 33⟩, Batch.frame first⟩, [], 1⟩
private def start : Replica := ⟨disk, initial, .idle⟩
private def saved : Store := { disk with log := [command], committed := 2 }
private def finish : Replica := ⟨saved, corrected, .idle⟩
private def run (events : List Event) := events.foldlM (Replica.step 7) start

private theorem aligned : Aligned 7 start := by
  exact ⟨rfl, initial, [], [], by decide, rfl, rfl, by simp, .done⟩

-- Each disk has acknowledged the two frames. Only the first command
-- has reached this replica's local snapshot so far.
private def writer : Writer segment Record := { issued := [first, change], counts := fun _ => 2 }
private theorem chosen : Chosen initial command corrected := by
  have savedFrame : initial.book.commit writer 1 = some (corrected.book, change) := by decide
  exact .append rfl savedFrame

private theorem cut : Execution 7 start [.deliver command, .saved, .restart false, .restart false] finish := by
  let writing := { start with phase := Phase.writing command }
  let waiting : Replica := ⟨saved, initial, .awaitingApply command⟩
  exact .step (t := writing) trivial (by decide +revert)
    (.step (t := waiting) ⟨_, chosen⟩ rfl
      (.step (t := finish) trivial (by decide +revert) (.step trivial (by decide) .done)))

example : ∃ entries, Run initial entries corrected := (cut.project aligned).2

private def frozen : State := { corrected with applied := 3, fenced := true }
private def retired : Replica := ⟨{ saved with log := [command, stop], committed := 3 }, frozen, .idle⟩

-- Lose the callback a second time, now at the stop. Derive the retry
-- result and the bytes Bob reads from the contract for this execution.
private theorem contract : QuorumKit.Specification.AppendGuarantee (History.result change) change.value
    (History.view corrected.book) (History.view frozen.book) := by
  let writing := { finish with phase := Phase.writing stop }
  let waiting : Replica := ⟨retired.disk, corrected, .awaitingApply stop⟩
  have stoppedRun : Execution 7 finish [.deliver stop, .saved, .restart true] retired :=
    .step (t := writing) trivial (by decide +revert)
      (.step (t := waiting) ⟨frozen, .stop⟩ rfl (.step trivial (by decide +revert) .done))
  have savedFrame : initial.book.commit writer 1 = some (finish.state.book, change) := by decide
  exact stoppedRun.guarantee (cut.project aligned).1 savedFrame

example : (History.view frozen.book).lookup 42 [42, 0, 255] = some ⟨7, 1⟩ :=
  (contract.retry _ _).mpr ⟨rfl, rfl⟩

example : (History.view frozen.book).reads 1 1 [change.value] ∧
    ∀ page, (History.view frozen.book).reads 1 1 page → page[0]? = some [42, 0, 255] := by
  constructor
  · exact ⟨[⟨segment, [first, change], none⟩], [change], by decide, by decide, rfl⟩
  · intro page observed
    exact contract.read _ _ _ observed 0 (by decide) rfl

#guard run [.deliver command, .restart false] == some start
#guard run [.deliver command, .saved, .restart false] == some finish
#guard run [.deliver command, .saved, .apply, .restart true] == some finish
#guard (run [.deliver stop]).isNone
#guard (run [.deliver command, .apply]).isNone
#guard (run [.deliver command, .saved, .snapshot]).isNone
#guard (run [.deliver command, .saved, .apply, .deliver command]).isNone
#guard (run [.deliver command, .restart true, .saved]).isNone
#guard (boot 7 { saved with log := [] }).isNone
#guard (boot 8 saved).isNone

private def stopped : List Event :=
  [.deliver command, .saved, .apply, .deliver stop, .saved, .apply, .snapshot]

-- Two 32-byte frame headers and four bytes of payload.
private def ops : List Event :=
  [.file (.write 68), .file .syncData, .file .syncDirectory, .file .writeManifest,
   .file .syncManifest, .file .rename, .file .syncDirectory, .file (.truncate 3)]

-- Crash at every file callback. Both generations must recover the stop
-- and the original reply, even after a second snapshot and restart.
#guard (List.range (ops.length + 1)).all fun n => [false, true].all fun switched =>
  let events := stopped ++ ops.take n ++ [.restart switched, .snapshot] ++ ops ++ [.publish, .restart false]
  match run events with
  | none => false
  | some replica => replica.disk.log.isEmpty && replica.state.fenced && replica.state.applied == 3 &&
      retry replica.state.book.results (some 42) change.value == .committed ⟨7, 1⟩

#guard (run (stopped ++ ops.take 6 ++ [.publish])).isNone
#guard (run (stopped ++ ops ++ [.file .fail, .publish])).isNone

end HistoryTests.PartitionHost
