import QuorumKit.SegmentedLog.Journal
import QuorumKit.SegmentedLog.Roll

/-!
# Did Alice's retry append the correction twice?

Run one log with three replicas. Stop the coordinator after the archive
saves its fence. The next coordinator starts with the committed intent
and an empty inbox. Number observations so a gap survives copying the log.
-/

open QuorumKit.SegmentedLog

private abbrev Bytes := List UInt8
private abbrev Item := AppendRecord Bytes
private abbrev Tape := IO.Ref Nat

private def emit (tape : Tape) (kind : String) (fields : List Nat) : IO Unit := do
  let number ← tape.modifyGet fun prior => (prior + 1, prior + 1)
  IO.println (String.intercalate " " ([toString number, kind] ++ fields.map toString))

private def expect {α : Type} (value : Option α) (operation : String) : IO α :=
  match value with
  | some result => pure result
  | none => throw (IO.userError operation)

private def assignment (segment : Segment) :=
  [segment.number, segment.generation, segment.writer] ++ segment.copies

/-- Each disk saves the request ID with its bytes. The producer stream
can restart at sequence one without changing the request ID. -/
private structure Group (segment : Segment) where
  writer : Writer segment Item := {}
  copies : Nat → List Item := fun _ => []

private def append {segment : Segment} (tape : Tape) (book : Journal Bytes) (group : Group segment)
    (stream sequence key : Nat) (bytes : Bytes) (lose := false) : IO (Journal Bytes × Group segment) := do
  emit tape "call" ([stream, sequence, key] ++ bytes.map UInt8.toNat)
  let (issued, frame) ← expect (book.issue group.writer segment.writer key bytes) "issue"
  emit tape "issue" [segment.number, segment.generation, segment.writer, frame.record.position.offset]

  let mut writer := issued
  let mut copies := group.copies
  for peer in segment.copies do
    let before : Disk segment peer Item := { saved := copies peer }
    let staged ← expect (before.stage segment.writer frame) "stage"
    let disk := staged.flush
    let prior := copies
    copies := fun other => if peer = other then disk.saved else prior other

    let saved ← expect disk.saved.getLast? "flush"
    emit tape "flush" ([segment.number, peer, disk.saved.length, saved.request] ++ saved.value.map UInt8.toNat)
    writer := writer.hear disk.ack
    emit tape "ack" [disk.ack.segment.number, disk.ack.sender, disk.ack.count]

  emit tape "commit" [segment.number, writer.committed]
  let (next, saved) ← expect (book.commit writer frame.index) "save"
  let result := [saved.request, saved.position.lineage, saved.position.offset]
  emit tape "save" result
  if lose then emit tape "lost" [key] else emit tape "reply" result
  return (next, ⟨writer, copies⟩)

private def first : Segment := ⟨7, 0, 1, 0, 1, [1, 2, 3]⟩
private def request : Plan := ⟨8, first, 2, [2, 3, 4]⟩

private def roll (tape : Tape) (book : Journal Bytes) (old : Group first) :
    IO (Journal Bytes × Entry Item × Page Item) := do
  let slot ← expect (Roll.reserve (Value := Item) first none request) "intent"
  let op := slot.plan.operation
  emit tape "intent" ([op, first.number, first.generation, slot.plan.writer] ++ slot.plan.copies)

  let archive : Disk first 3 Item := { saved := old.copies 3 }
  let (closed, _) ← expect (slot.fence archive) "fence"
  emit tape "fence" [op, first.number, 3, closed.saved.length]
  emit tape "crash" [op]

  -- Discard the report. Only the saved slot and the disk cross the crash.
  let recovered ← expect (Roll.reserve first (some slot) request) "recover"
  emit tape "recover" [recovered.plan.operation]
  let (disk, report) ← expect (recovered.fence closed.recover) "report"
  emit tape "report" [op, report.segment.number, report.sender, report.records.length]

  let published := recovered.publish request [report]
  let .sealed records none := published.entry | throw (IO.userError "seal")
  emit tape "seal" [op, first.number, records.length]
  let linked := published.link request
  let some (.done successor) := linked.resume | throw (IO.userError "link")
  emit tape "link" ([op, successor.start] ++ assignment successor)
  let moved ← expect (book.roll first linked.entry) "activate"
  emit tape "activate" [moved.active.number, moved.active.writer]

  -- A delayed append from the previous writer reaches the fenced disk.
  let other : Disk first 2 Item := { saved := old.copies 2 }
  let leader : Writer moved.active Item := {}
  unless (leader.hear other.ack).counts 2 = 0 do throw (IO.userError "late ACK")
  emit tape "stale-ack" [first.number, other.ack.sender, other.ack.count]

  let (_, late) ← expect (old.writer.append first.writer ⟨99, [99], first.address records.length⟩) "late frame"
  unless (disk.stage first.writer late).isNone do throw (IO.userError "late append")
  emit tape "refuse" [first.number, first.generation, first.writer, report.sender]

  let prior ← expect (Page.sealed first linked.entry disk.saved) "sealed copy"
  return (moved, linked.entry, prior)

private def consume (tape : Tape) (book : Journal Bytes) (pages : List (Page Item))
    (offset count : Nat) : IO Unit := do
  match read book.first pages offset count with
  | .expired start => emit tape "expired" [book.first.lineage, offset, start]
  | .retry => throw (IO.userError "missing page")
  | .records items =>
    emit tape "fresh" [book.first.lineage, offset, count, items.length]
    for item in items do
      emit tape "record" ([item.position.offset, item.request] ++ item.value.map UInt8.toNat)

def main : IO Unit := do
  let tape ← IO.mkRef 0
  let book : Journal Bytes := ⟨first, first, []⟩
  emit tape "open" (first.lineage :: assignment first)
  let (one, north) ← append tape book ({} : Group first) 10 1 41 [41]
  let (two, old) ← append tape one north 10 2 42 [42, 0, 255] true
  let (moved, decision, prior) ← roll tape two old

  -- Alice reconnects. Sequence one on stream 11 still names request 42.
  let payload : Bytes := [42, 0, 255]
  emit tape "call" ([11, 1, 42] ++ payload.map UInt8.toNat)
  let .committed position := retry moved.results (some 42) payload | throw (IO.userError "retry")
  emit tape "reply" [42, position.lineage, position.offset]
  let (three, current) ← append tape moved ({} : Group moved.active) 11 2 43 [43]

  let disk : Disk moved.active moved.active.writer Item := { saved := current.copies moved.active.writer }
  let tail ← expect (Page.fresh three.active .active current.writer disk) "barrier"
  emit tape "barrier" [three.active.number, current.writer.committed]
  consume tape three [prior, tail] position.offset 2

  let trimmed ← expect (three.expire first decision) "expire"
  emit tape "expire" [first.number, trimmed.first.start]
  consume tape trimmed [tail] position.offset 1
  emit tape "barrier" [trimmed.active.number, current.writer.committed]
  consume tape trimmed [tail] trimmed.first.start 1
  emit tape "end" []
