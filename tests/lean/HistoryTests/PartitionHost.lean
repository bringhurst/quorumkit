import QuorumKit.SegmentedLog.History.Synced
import QuorumKit.SegmentedLog.History.Tickets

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

namespace Late
open QuorumKit.SegmentedLog.Callbacks

-- Both opens start a save with sequence 1. The worker must check the
-- incarnation before using that number. Otherwise the old completion
-- could make the new command durable before its disk write finishes.
private def opened : Worker := ⟨disk, initial, ⟨1, 0⟩, .idle⟩
private def saving : Worker := ⟨disk, initial, ⟨2, 1⟩, .save command⟩
private def waiting : Worker := ⟨saved, initial, ⟨2, 2⟩, .apply⟩
private def applied : Worker := ⟨saved, corrected, ⟨2, 3⟩, .idle⟩
private def old : Input := .callback ⟨1, 1⟩ .synced
private def synced : Input := .callback ⟨2, 1⟩ .synced
private def apply : Input := .callback ⟨2, 2⟩ .apply
private def packets : List Input := [.packet command, .restart false, .packet command, old]

private theorem retrySave : Dispatch 7 opened packets saving [.deliver command, .restart false, .deliver command] := by
  let writing : Worker := ⟨disk, initial, ⟨1, 1⟩, .save command⟩
  let again : Worker := ⟨disk, initial, ⟨2, 0⟩, .idle⟩
  exact .step (t := writing) ⟨_, chosen⟩ rfl
    (.step (t := again) trivial (by decide +revert)
      (.step (t := saving) ⟨_, chosen⟩ rfl (.step trivial rfl .done)))

-- The second sync callback is a duplicate. The disk advanced once.
-- The application gets its command from the last slot on that disk.
private theorem finishSave : Dispatch 7 saving [synced, synced, apply] applied [.saved, .apply] := by
  exact .step (t := waiting) trivial rfl
    (.step (t := waiting) trivial rfl (.step trivial (by decide) .done))

-- At any later cut, even if a later command also waits for a sync,
-- another notification for this save changes nothing.
example {last : Worker} {inputs events} (rest : Dispatch 7 applied inputs last events)
    (result : Completion) : last.step 7 (.callback saving.ticket result) = some last := by
  have later : Dispatch 7 waiting (synced :: apply :: inputs) last (.apply :: events) :=
    .step (t := waiting) trivial rfl (.step (t := applied) trivial (by decide) rest)
  exact later.duplicate (w := saving) (input := synced) rfl (by decide) result

example : ∃ after, Represents applied after ∧ Execution 7 ⟨disk, initial, .writing command⟩ [.saved, .apply] after :=
  finishSave.project (.save ⟨_, chosen⟩)

example : ∃ after, Represents saving after ∧ Execution 7 start [.deliver command, .restart false, .deliver command] after :=
  retrySave.project .idle

-- When the worker restarts between sync and application, recovery
-- applies the saved frame. The delayed application cannot charge it again.
private def reopen : Worker := ⟨saved, corrected, ⟨3, 0⟩, .idle⟩
#guard packets.foldlM (Worker.step 7) opened == some saving
#guard (saving.step 7 (.callback ⟨2, 1⟩ .apply)).isNone
#guard (waiting.step 7 .snapshot).isNone
#guard [synced, Input.restart true, apply].foldlM (Worker.step 7) saving == some reopen

example : (History.view reopen.state.book).lookup 42 change.value = some ⟨7, 1⟩ := by
  have reopened : Dispatch 7 applied [.restart true, apply] reopen [.restart true] :=
    .step (t := reopen) trivial (by decide) (.step trivial rfl .done)
  have stable : Aligned 7 finish := (cut.project aligned).1
  have frame : initial.book.commit writer 1 = some (applied.state.book, change) := by decide
  have promise := reopened.guarantee (replica := finish) .idle stable frame
  exact (promise.retry _ _).mpr ⟨rfl, rfl⟩

-- Start one step earlier, while the first apply callback is still in
-- flight. No later packet brings the correction back. Both restarts
-- must find it on disk, even if the old callback arrives between them.
private def delayed : List Input := [.restart true, apply, .restart false]
private def twice : Worker := ⟨saved, corrected, ⟨4, 0⟩, .idle⟩

example : (History.view twice.state.book).lookup 42 change.value = some ⟨7, 1⟩ := by
  have packets : Authorized 7 waiting delayed := by
    intro earlier cmd later _ cut _
    have present : Input.packet cmd ∈ delayed := cut ▸ List.mem_append_right _ List.mem_cons_self
    simp [delayed, apply] at present

  have run : delayed.foldlM (Worker.step 7) waiting = some twice := by decide
  -- Both transmissions carried the decision. The old callback has no
  -- vote or frame to offer. Recover the witness from the pending save.
  obtain ⟨_, _, _, promise⟩ := retrySave.synced_append (replica := start) (segment := segment)
    (slot := 2) (index := 1) (item := change) .idle aligned rfl rfl packets run rfl
  exact (promise.retry _ _).mpr ⟨rfl, rfl⟩

-- Ticket 4 belongs to the payload write. A duplicate cannot stand in
-- for the sync at 5. Ticket 10 belongs to the directory sync after the
-- rename. No earlier callback can authorize prefix truncation.
private def copy : List Input := [.snapshot, .callback ⟨2, 4⟩ (.file (.write 68)),
  .callback ⟨2, 4⟩ (.file (.write 68)), .callback ⟨2, 5⟩ (.file .syncData),
  .callback ⟨2, 6⟩ (.file .syncDirectory), .callback ⟨2, 7⟩ (.file .writeManifest),
  .callback ⟨2, 8⟩ (.file .syncManifest), .callback ⟨2, 9⟩ (.file .rename)]

private def publish : List Input := [.callback ⟨2, 10⟩ (.file .syncDirectory),
  .callback ⟨2, 11⟩ (.file (.truncate 2)), .callback ⟨2, 12⟩ .publish]

#guard ((copy ++ [Input.callback ⟨2, 10⟩ .publish]).foldlM (Worker.step 7) applied).isNone
#guard ((copy ++ [Input.callback ⟨2, 10⟩ (.file (.truncate 1))]).foldlM (Worker.step 7) applied).isNone
#guard (List.range (copy.length + publish.length + 1)).all fun n => [false, true].all fun switched =>
  let cut := (copy ++ publish).take n ++ [.restart switched, .snapshot, synced]
  match cut.foldlM (Worker.step 7) applied with
  | none => false
  | some worker => worker.state == corrected && worker.ticket == ⟨3, 1⟩ &&
    (worker.disk.log.isEmpty == (n ≥ copy.length + 2))

-- Lose the reply to the directory sync just after rename. The worker
-- has stopped. No more callbacks or packets have to arrive before boot.
private def failedSync := apply :: copy ++ [Input.callback ⟨2, 10⟩ (.file .fail)]

example (switched : Bool) : ∃ fresh,
    (failedSync ++ [Input.restart switched]).foldlM (Worker.step 7) waiting = some fresh ∧
    fresh.job = .idle ∧ (History.view fresh.state.book).lookup 42 change.value = some ⟨7, 1⟩ := by
  have trusted : Authorized 7 waiting failedSync := by
    intro earlier cmd later _ cut _
    have present : Input.packet cmd ∈ failedSync := cut ▸ List.mem_append_right _ List.mem_cons_self
    simp [failedSync, apply, copy] at present
  -- Evaluate only the prefix. The proof has to construct the restart
  -- under both manifest choices and recover the same saved result.
  have stopped : (failedSync.foldlM (Worker.step 7) waiting).isSome := by decide
  obtain ⟨worker, run⟩ := Option.isSome_iff_exists.mp stopped
  obtain ⟨fresh, booted, idle, _, _, _, guarantee⟩ := retrySave.recovered_append
    (replica := start) (segment := segment) (slot := 2) (index := 1) (item := change)
    .idle aligned rfl rfl trusted run switched
  exact ⟨fresh, by simp [List.foldlM_append, run, booted], idle, (guarantee.retry _ _).mpr ⟨rfl, rfl⟩⟩

end Late
end HistoryTests.PartitionHost
