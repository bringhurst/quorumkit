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

-- The partition snapshot covers only the first command. Each data
-- replica already has both frames. Receive one ACK per assigned disk.
private def issued : Writer segment Record := { issued := [first, change] }
private def writer := ((issued.hear ⟨segment, 1, 2⟩).hear ⟨segment, 2, 2⟩).hear ⟨segment, 3, 2⟩
private def sent (peer : Nat) : List Ack := if peer ∈ segment.copies then [⟨segment, peer, 2⟩] else []

private theorem heard : History.Backed writer (fun ack => ack ∈ sent ack.sender) := by
  have empty : History.Backed issued (fun ack => ack ∈ sent ack.sender) := fun _ => .inl rfl
  exact ((empty.hear (ack := ⟨segment, 1, 2⟩) (by decide)).hear (ack := ⟨segment, 2, 2⟩)
    (by decide)).hear (ack := ⟨segment, 3, 2⟩) (by decide)

private def data (peer : Nat) : Disk segment peer Record := { saved := [first, change] }

private theorem delivery {peer : Nat} (member : peer ∈ segment.copies) :
    History.Run writer.issued (data peer) (sent peer) [] := by
  -- Both frames arrive before the first flush. Restart the disk after
  -- it sends the cumulative ACK. The writer can still count that ACK.
  have valid : segment.valid := by decide
  have one : History.Run writer.issued ({ pending := [first] } : Disk segment peer Record) [] [] :=
    .stage (sender := 1) (frame := ⟨segment, 0, first⟩) .start rfl
      (by simp [Disk.stage, valid, member, show segment.writer = 1 from rfl])
  have two : History.Run writer.issued ({ pending := [first, change] } : Disk segment peer Record) [] [] :=
    .stage (sender := 1) (frame := ⟨segment, 1, change⟩) one rfl
      (by simp [Disk.stage, valid, member, show segment.writer = 1 from rfl])
  simp only [sent, member, ↓reduceIte]
  exact two.flush.ack.restart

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

-- Lose the callback a second time, now at the stop.
private theorem stoppedRun : Execution 7 finish [.deliver stop, .saved, .restart true] retired := by
  let writing := { finish with phase := Phase.writing stop }
  let waiting : Replica := ⟨retired.disk, corrected, .awaitingApply stop⟩
  exact .step (t := writing) trivial (by decide +revert)
    (.step (t := waiting) ⟨frozen, .stop⟩ rfl (.step trivial (by decide +revert) .done))

private def files (peer : Nat) : Batch.Files :=
  ⟨⟨segment, peer, 2, 68, false⟩, Batch.frame first ++ Batch.frame change, [0, 33]⟩

-- Use any of the three disk histories. The bytes at offset 1 and the
-- reply after restart must come from the same acknowledged frame.
private theorem from_copy {peer : Nat} (member : peer ∈ segment.copies) (tail : Batch.Bytes) (index : List Nat) :
    (∃ loaded offsets, Batch.recover segment peer
      { files peer with data := (files peer).data ++ tail, index } = some (loaded, offsets) ∧
      loaded.saved[1]? = some change) ∧
    QuorumKit.Specification.AppendGuarantee (History.result change) change.value
      (History.view corrected.book) (History.view frozen.book) := by
  have savedFrame : initial.book.commit writer 1 = some (finish.state.book, change) := by decide
  have synced : Batch.prepare (data peer) = some (files peer) := by
    simp only [Batch.prepare, Batch.belongs, member, decide_true]
    rfl
  exact (stoppedRun.from_disk member (delivery member) heard synced tail index savedFrame
    (cut.project aligned).1).2

private theorem contract : QuorumKit.Specification.AppendGuarantee (History.result change) change.value
    (History.view corrected.book) (History.view frozen.book) :=
  (from_copy (peer := 3) (by decide) [255] [0, 100]).2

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
