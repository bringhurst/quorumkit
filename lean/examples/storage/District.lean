import QuorumKit.AtomicCommit.TwoPhase
import QuorumKit.Placement.Repair
import QuorumKit.SegmentedLog.Inventory
import QuorumKit.SegmentedLog.Requests
import QuorumKit.SegmentedLog.Stream
import QuorumKit.Sharding.Lineage
import QuorumKit.Sharding.Transfer

/-!
# Where can Bob find his payment after the district moves?

Run one district with three metadata services. The default model
sequences updates in memory. The native and Java hosts append the same
updates through Raft. All three use the same simulated data disks.
Each event on the caller tape also appears on the operator tape.
-/

open QuorumKit.SegmentedLog QuorumKit.Sharding QuorumKit.AtomicCommit
open QuorumKit.Placement

namespace District

-- One metadata journal per group. A read returns the applied journal
-- after a quorum check. A comma separates charges and a bar separates updates.
abbrev Exchange := String → IO String

private def model : IO Exchange := do
  let logs ← IO.mkRef (fun _ : String => "")
  let failed ← IO.mkRef false

  return fun request => do
    let verb :: group :: fields := request.splitOn " " | throw (IO.userError request)
    let before ← logs.get
    let mut applied := before group

    match verb with
    | "put" =>
      let entry := String.intercalate " " fields
      applied := if applied.isEmpty then entry else applied ++ "|" ++ entry
      let saved := applied
      logs.set fun peer => if peer == group then saved else before peer
    | "crash" => failed.set true
    | "read" | "snapshot" | "cut" | "heal" => pure ()
    | _ => throw (IO.userError request)

    let leader := if group == "7" && (← failed.get) then "b 2" else "a 1"
    return leader ++ " " ++ applied

structure Tape where
  exchange : Exchange
  operator : IO.FS.Handle
  caller : IO.FS.Handle
  clock : IO.Ref Nat

private def Tape.note (tape : Tape) (event : String) (publicEvent := false) : IO Unit := do
  let tick ← tape.clock.modifyGet fun tick => (tick + 1, tick + 1)
  let line := s!"{tick} {event}"
  tape.operator.putStrLn line
  if publicEvent then tape.caller.putStrLn line

private def Tape.request (tape : Tape) (verb : String) (group : Nat) (entry := "") :
    IO (String × List String) := do
  let request := s!"{verb} {group}" ++ (if entry.isEmpty then "" else " " ++ entry)
  let response ← tape.exchange request
  let peer :: term :: fields := response.splitOn " " | throw (IO.userError response)
  let image := String.intercalate " " fields
  let journal := if image.isEmpty then [] else image.splitOn "|"

  unless term.toNat?.isSome && !peer.isEmpty do throw (IO.userError response)
  if verb == "put" && journal.getLast? != some entry then throw (IO.userError "commit failed")
  tape.note s!"raft {peer} {term} {journal.length} {request}"
  return (peer, journal)

private def Tape.commit (tape : Tape) (group : Nat) (entry : String) : IO Unit := do
  discard <| tape.request "put" group entry

private def requireSome (value : Option α) (reason : String) : IO α := do
  let some result := value | throw (IO.userError reason)
  return result

-- Log IDs are unique across districts. Each range here has one segment.
abbrev Fee := AppendRecord (Nat × String)

private def encode (charge : Fee) : String :=
  s!"{charge.request} {charge.value.1} {charge.value.2} {charge.position.lineage} {charge.position.offset}"

private def decode (fields : String) : Option Fee := do
  let [request, key, name, log, offset] := fields.splitOn " " | none
  return ⟨← request.toNat?, (← key.toNat?, name), ⟨← log.toNat?, ← offset.toNat?⟩⟩

private def image (charges : List Fee) := String.intercalate "," (charges.map encode)

private def restore (journal : List String) : IO (List Fee) := do
  let some saved := journal.reverse.find? (·.startsWith "image ")
    | throw (IO.userError "missing state")
  let fields := (saved.drop 6).toString.splitOn ","
  requireSome (fields.mapM decode) "bad snapshot"

private def parent : Row 16 := ⟨⟨12, 4⟩, 7, 1⟩
private def west : Row 16 := ⟨⟨12, 0⟩, 11, 2⟩
private def east : Row 16 := ⟨⟨0, 4⟩, 12, 2⟩
private def joined : Row 16 := ⟨⟨12, 4⟩, 13, 3⟩
private def rows : List (Row 16) :=
  [parent, ⟨⟨4, 6⟩, 8, 1⟩, ⟨⟨6, 8⟩, 9, 1⟩, ⟨⟨8, 12⟩, 10, 1⟩]

/-- Each range starts a new log at zero. The merged range opens on D
once D has replaced C. Save the assignment with the grant to serve. -/
private def firstSegment (row : Row 16) : Segment :=
  let copies := if row == joined then [1, 2, 4] else [1, 2, 3]
  ⟨row.group, 0, row.generation, 0, 1, copies⟩

private def original := firstSegment parent

private def header (segment : Segment) : String :=
  let copies := String.intercalate "," (segment.copies.map toString)
  s!"{segment.generation} {segment.number} {segment.start} {segment.writer} {copies}"

private def rowEntry (row : Row 16) :=
  s!"row {row.arc.start.val} {row.arc.stop.val} segment {header (firstSegment row)}"

private def activation (operation : Nat) (segment : Segment) :=
  s!"activate {operation} segment {header segment}"

private def Tape.observe (tape : Tape) (segment : Segment) : IO Unit :=
  tape.note s!"segment {segment.lineage} {header segment}"

/-- Reopen the writer from the snapshot of the range's own journal. -/
private def restoreSegment (row : Row 16) (operation : Nat) (journal : List String) :
    Option Segment := do
  let entry ← journal.getLast?
  let ["activate", change, "segment", generation, number, start, writer, copies] :=
    entry.splitOn " " | none

  let segment : Segment := ⟨row.group, ← number.toNat?, ← generation.toNat?, ← start.toNat?,
    ← writer.toNat?, ← (copies.splitOn ",").mapM String.toNat?⟩
  guard (change.toNat? == some operation && segment.generation == row.generation)
  guard (segment.valid && segment.number == 0 && segment.start == 0)
  return segment

private def authority (book : Directory 16) (key : Fin 16) : IO (Gate 16) := do
  let gates := book.gates (fun group => if group == 7 then 90 else 1)
  requireSome (gates.find? fun gate => gate.row.arc.contains key && !gate.retired) "paused"

private def route (writer : Route) := s!"{writer.group} {writer.generation} {writer.term}"

private def offer (tape : Tape) (book : Directory 16) (number : Nat) (key : Fin 16)
    (name : String) : IO Unit := do
  tape.note s!"call {number} {key.val} {name}" true
  let gate ← authority book key
  let request : Request 16 := ⟨⟨number, 1, 1⟩, key, gate.route⟩
  unless (gate.apply request).2 == .accepted do throw (IO.userError "admission")
  tape.note s!"accept {number} {key.val} {route gate.route}"

private structure Tail (segment : Segment) where
  writer : Writer segment Fee := {}
  saved : Nat → List Fee := fun _ => []

/-- The writer hears from each disk only after its flush. The result
book and the charge enter the committed image in the same update. -/
private def append (tape : Tape) (book : Directory 16) (segment : Segment) (tail : Tail segment)
    (number : Nat) (key : Fin 16) (name : String) (lose := false) (prior : List Fee := []) :
    IO (Tail segment) := do
  let gate ← authority book key
  unless gate.row.group == segment.lineage && gate.row.generation == segment.generation do
    throw (IO.userError "segment belongs to another owner")
  offer tape book number key name

  let position := segment.address tail.writer.issued.length
  let charge : Fee := ⟨number, (key.val, name), position⟩
  discard <| requireSome (record (prior ++ tail.writer.issued) charge) "duplicate request"
  let (sent, frame) ← requireSome (tail.writer.append segment.writer charge) "append"
  let mut writer := sent
  let mut saved := tail.saved

  for copy in segment.copies do
    let disk : Disk segment copy Fee := { saved := saved copy }
    let staged ← requireSome (disk.stage segment.writer frame) "gap"
    let flushed := staged.flush
    let before := saved
    saved := fun peer => if peer == copy then flushed.saved else before peer
    tape.note s!"save {copy} {encode charge}"

    writer := writer.hear flushed.ack
    tape.note s!"ack {segment.lineage} {segment.generation} {copy} {flushed.ack.count}"

  -- The ACKs count records in this segment. The reply names a log offset.
  unless frame.index < writer.committed do throw (IO.userError "behind")

  tape.commit segment.lineage s!"issue {encode charge}"
  tape.note s!"issue {encode charge}"
  if lose then tape.note s!"lost {number}" else tape.note s!"reply {encode charge}" true
  return ⟨writer, saved⟩

private def closeTail (tape : Tape) (segment : Segment) (tail : Tail segment)
    (responders : List Nat) : IO (Entry Fee) := do
  let intent := (Entry.active : Entry Fee).apply segment segment .stop
  tape.commit segment.lineage "stop"
  let mut reports := []

  for copy in responders do
    let disk : Disk segment copy Fee := { saved := tail.saved copy }
    let (closed, report) ← requireSome (disk.freeze segment) "fence"
    unless closed.recover.fenced do throw (IO.userError "lost fence")
    tape.note s!"fence {segment.lineage} {segment.generation} {copy} {report.records.length}"
    reports := report :: reports

  let decision := intent.apply segment segment (.publish reports)
  let .sealed records none := decision | throw (IO.userError "seal")
  tape.commit segment.lineage s!"seal {records.length}"
  let copies := String.intercalate "," (responders.map toString)
  tape.note s!"seal {segment.lineage} {records.length} {copies}"
  return decision

private def rowsText (assignments : List (Row 16)) : String :=
  String.intercalate "," <| assignments.map fun row =>
    s!"{row.arc.start.val}:{row.arc.stop.val}:{row.group}:{row.generation}"

private def intentText (task : Task 16) : String :=
  let edit := task.edit
  let groups := String.intercalate "," (task.groups.map toString)
  s!"intent {edit.operation} {edit.version} {groups} {rowsText edit.sources} {rowsText edit.targets}"

private def parseRow (text : String) : Option (Row 16) := do
  let [start, stop, owner, epoch] := text.splitOn ":" | none
  let first ← start.toNat?
  let limit ← stop.toNat?
  if valid : first < 16 ∧ limit < 16 then
    return ⟨⟨⟨first, valid.1⟩, ⟨limit, valid.2⟩⟩, ← owner.toNat?, ← epoch.toNat?⟩
  else none

/-- The original committed map is the checkpoint. Replay the pending
edit against it and check the participant list before resuming. -/
private def recoverEdit (table : RangeMap 16) (entry : String) :
    Option (Directory 16 × Edit 16) := do
  let ["intent", operation, version, _, sources, targets] := entry.splitOn " " | none
  let edit : Edit 16 := ⟨← operation.toNat?, ← version.toNat?,
    ← (sources.splitOn ",").mapM parseRow, ← (targets.splitOn ",").mapM parseRow⟩
  let book : Directory 16 := { table }
  let reserved ← book.reserve edit
  let task ← reserved.lookup edit.operation
  guard (intentText task == entry)
  return (reserved, edit)

/-- Read the new leader's seal and the directory group's intent. The
first coordinator's pending changes are gone. -/
private def reopen (tape : Tape) (table : RangeMap 16) (disk : List Fee) :
    IO (Entry Fee × Directory 16 × Edit 16) := do
  let (prior, before) ← tape.request "read" 7
  let (next, journal) ← tape.request "crash" 7
  unless journal == before do throw (IO.userError "journal changed during election")
  if prior == next then throw (IO.userError "old leader")

  unless journal.head? == some (rowEntry parent) do throw (IO.userError "lost segment header")
  let some last := journal.getLast? | throw (IO.userError "empty log")
  let ["seal", count] := last.splitOn " " | throw (IO.userError "unsealed")
  let length ← requireSome count.toNat? "bad length"
  let records := disk.take length
  unless records.length == length &&
      records.all (fun charge => journal.contains s!"issue {encode charge}") do
    throw (IO.userError "missing charge")

  let (_, directory) ← tape.request "read" 10
  let intent ← requireSome directory.getLast? "lost intent"
  let (reserved, edit) ← requireSome (recoverEdit table intent) "bad intent"
  unless edit.sources == [parent] &&
      journal.contains s!"freeze {edit.operation} {parent.generation}" do
    throw (IO.userError "missing retirement")
  let stopped ← requireSome (reserved.apply edit.operation .freeze) "lost freeze"
  return (.sealed records none, stopped, edit)

private def affected (edit : Edit 16) :=
  (List.finRange 16).filter fun key => edit.sources.any (·.arc.contains key)

private def freeze (tape : Tape) (book : Directory 16) (edit : Edit 16) : IO (Directory 16) := do
  let reserved ← requireSome (book.reserve edit) "overlap"
  let task ← requireSome (reserved.lookup edit.operation) "intent"
  tape.commit 10 (intentText task)

  for source in edit.sources do
    tape.commit source.group s!"freeze {edit.operation} {source.generation}"

  let stopped ← requireSome (reserved.apply edit.operation .freeze) "stop"
  for key in affected edit do
    let gate ← authority book key
    tape.note s!"retire {edit.operation} {key.val} {route gate.route}"
  return stopped

private def path (range : Range 16) (key : Fin 16) :=
  String.intercalate "," ((range.past.path key).map fun tip => s!"{tip.1}:{tip.2}")

/-- A target stores the frozen request results before preparing. Group 10
sequences map commits. Every group keeps its own transaction vote. -/
private def handoff (tape : Tape) (book : Directory 16) (edit : Edit 16)
    (ranges : List (Range 16)) (charges : List Fee) : IO (Directory 16) := do
  let operation := edit.operation
  let bytes := (image charges).toUTF8.data.toList
  let frozen ← requireSome (book.apply operation (.seal bytes)) "seal image"
  for target in edit.targets do
    tape.commit target.group s!"image {image charges}"
    let (_, journal) ← tape.request "read" target.group
    unless (← restore journal) == charges do throw (IO.userError "bad copy")

  let verified ← requireSome (frozen.apply operation (.verify bytes)) "verify"
  let task ← requireSome (verified.lookup operation) "reservation"
  let transaction : Transaction := ⟨operation, task.groups⟩
  let mut votes := []
  for participant in task.groups do
    let disk := Participant.prepare {} transaction transaction participant .prepared
    let vote ← requireSome disk.vote "vote"
    tape.commit participant s!"prepare {operation}"
    votes := Reply.mk transaction participant vote :: votes

  let some .commit := transaction.decide none votes | throw (IO.userError "not ready")
  let decision := Decision.mk operation task.groups true
  tape.commit 10 s!"commit {operation}"
  let published ← requireSome (verified.apply operation (.publish decision)) "map"
  tape.note s!"map {operation} {published.version}"
  for target in edit.targets do
    tape.commit target.group (activation operation (firstSegment target))

  let active ← requireSome (published.apply operation .activate) "activate"
  for key in affected edit do
    let gate ← authority active key
    let range ← requireSome (ranges.find? (·.keys.contains key)) "lineage"
    unless range.tip.1 == gate.row.group do throw (IO.userError "wrong lineage")
    tape.note s!"activate {operation} {key.val} {route gate.route} {path range key}"
  return active

private def replayOld (tape : Tape) (book : Directory 16) (entry : Entry Fee) : IO Unit := do
  let old := parent.route 90
  let left ← authority book 14
  let right ← authority book 1
  let delayed : Request 16 := ⟨⟨41, 1, 1⟩, 14, old⟩
  let fresh := { delayed with route := left.route }
  let other : Request 16 := ⟨⟨42, 1, 1⟩, 1, right.route⟩
  let prior := Gate.mk parent 90 false []
  let stopped := prior.stop parent 90

  unless (stopped.apply delayed).2 == .retry && (left.apply delayed).2 == .retry &&
      refresh (some left.route) old == some left.route && (left.apply fresh [other]).2 == .retry &&
      entry.apply original original .stop == entry do throw (IO.userError "stale request")
  tape.note "stale coordinator route batch refused"

private def store (number : Nat) : Store := ⟨number, ⟨number, 1, number, false⟩, 8, 1⟩

private def compete (tape : Tape) : IO Slot := do
  let approve := fun operation owner => Plan.mk operation
    ⟨owner, 1, 0, [store 1, store 2, store 3], none, none⟩ 3 (store 4) ⟨3, 3, 3, 8⟩ []
  let slot := Slot.mk (store 4) none
  let first := approve 61 7
  let second := approve 62 8
  let held := slot.reserve first
  unless first.approved && second.approved && held.owner == some first &&
      held.reserve second == held do throw (IO.userError "spare")
  tape.commit 10 "reserve 4 61"
  tape.note "reserve 4 61 granted"
  tape.note "reserve 4 62 busy"
  return held

private def repair (tape : Tape) (entry : Entry Fee) (saved : Nat → List Fee)
    (extra : List Fee) (slot : Slot) : IO (List Fee) := do
  let owner ← requireSome slot.owner "missing reservation"
  unless owner.operation == 61 && owner.spare == store 4 && owner.original.group == 7 do
    throw (IO.userError "wrong reservation")

  let archive ← requireSome (entry.archive original) "archive"
  let returning := Inventory.mk original 0 3 extra
  let trimmed ← requireSome (archive.trim 3 returning) "trim"
  tape.note s!"trim 7 3 {extra.length} {trimmed.length}"
  let source := Inventory.mk original 0 3 trimmed
  let data ← requireSome (archive.fetch source) "source"

  -- D returns credit only after both records have reached disk.
  let payloads := data.map fun charge => (encode charge).toUTF8.data.toList
  let feed := Stream.Feed.mk ⟨owner.operation, 1⟩ payloads
  let credit := Stream.Window.mk data.length (feed.bytes data.length)
  let mut stream : Stream.Flow := { edge := credit }
  for (body, index) in feed.records.zipIdx do
    stream := (stream.step feed .send).step feed (.receive feed.id index body)
  stream := (stream.step feed .flush).step feed (.ack feed.id data.length credit)
  unless stream.acknowledged == data.length do throw (IO.userError "short repair")

  let published ← requireSome (archive.publish 4 ⟨original, 0, 4, data⟩) "publish"
  tape.note s!"copy 7 4 61 {feed.bytes stream.durable} {image data}"
  tape.commit 10 "publish 7 4 1"

  let reports := fun revision => [1, 2, 4].map fun peer =>
    Inventory.mk original revision peer (if peer == 4 then data else saved peer)
  let retired ← requireSome (published.retire 3 (reports 1)) "retire"
  tape.commit 10 "retire 7 3 2"
  for report in reports 2 do tape.note s!"inventory 7 2 {report.copy} {image report.saved}"
  unless !retired.canErase 3 returning (reports 2) &&
      retired.canErase 3 ⟨original, 2, 3, trimmed⟩ (reports 2) do throw (IO.userError "delete")
  tape.note "erase 7 2 3"
  return data

private def readList (tape : Tape) (reader log : Nat) (records : List Fee) : IO Unit := do
  tape.note s!"read {reader} {log} {image records}" true

private def run (tape : Tape) : IO Unit := do
  let table ← requireSome (RangeMap.check rows) "ring"
  let book : Directory 16 := { table }
  for row in rows do
    tape.commit row.group (rowEntry row)

  for key in List.finRange 16 do
    let gate ← authority book key
    tape.note s!"grant {key.val} {route gate.route}"

  tape.observe original
  -- Bob will get no reply from the first writer. The original two positions
  -- must still work after both the split and the merge.
  let alice ← append tape book original {} 41 14 "Steve"
  let both ← append tape book original alice 42 1 "Shirley" true

  -- Only C sees the next frame. A and B will close the log at two.

  -- Only disk 3 has this next record. The other two can seal without it.
  let extra : Fee := ⟨99, (1, "Gale"), original.address 2⟩
  let disk : Disk original 3 Fee := { saved := both.saved 3 }
  let (_, frame) ← requireSome (both.writer.append 1 extra) "pending append"
  let staged ← requireSome (disk.stage 1 frame) "extra record"
  tape.note "suffix 7 3 99"
  let paused := both.saved 2
  tape.note "pause 2"
  discard <| tape.request "cut" 8

  discard <| freeze tape book ⟨51, 0, [parent], [west, east]⟩
  discard <| closeTail tape original both [1, 2]

  let (entry, stopped, split) ← reopen tape table (both.saved 1)
  let .sealed records none := entry | throw (IO.userError "seal lost")
  let [west, east] := split.targets | throw (IO.userError "missing children")
  let source : Range 16 := { keys := parent.arc, tip := (7, records.length) }
  let division := source.divide split.operation west.group east.group
  let (left, right) ← requireSome division "split"
  let children ← handoff tape stopped split [left, right] records
  replayOld tape children entry
  let slot ← compete tape
  tape.note "return 3"

  -- Key 1 belongs to the eastern child. Restore the results from that
  -- group's journal before looking up the lost reply.
  tape.note "call 42 1 Shirley" true
  let eastGate ← authority children 1
  let (_, transferred) ← tape.request "read" eastGate.row.group
  -- Find the original position before allocating a slot on the new log.
  let requests ← restore transferred
  let .committed result := retry requests (some 42) (1, "Shirley") | throw (IO.userError "retry")
  let charge ← requireSome (requests.find? (·.position == result)) "charge"
  tape.note s!"reply {encode charge}" true
  let spare ← repair tape entry both.saved staged.flush.saved slot

  -- Neither child has a charge in its own log. Each still has a tail to
  -- seal. Follow the correct branch on each key when the ranges rejoin.
  let merge : Edit 16 := ⟨52, 1, [west, east], [joined]⟩
  let waiting ← freeze tape children merge
  for child in [west, east] do
    let segment := firstSegment child
    tape.observe segment
    discard <| closeTail tape segment {} [1, 2]

  let merged ← requireSome (left.merge right 13) "merge"
  let active ← handoff tape waiting merge [merged] requests

  let (_, snapshot) ← tape.request "snapshot" 13
  let recovered ← restore snapshot
  let reopened := restoreSegment joined merge.operation snapshot
  let finalSegment ← requireSome reopened "missing segment header"
  unless recovered == requests && finalSegment == firstSegment joined do
    throw (IO.userError "incomplete snapshot")

  discard <| tape.request "heal" 8
  unless paused.isPrefixOf recovered do throw (IO.userError "observer diverged")
  tape.note "resume 2"

  tape.observe finalSegment
  let current ← append tape active finalSegment {} 43 14 "Glen" false recovered

  let (_, confirmed) ← tape.request "read" 13
  let issues := current.writer.issued.map (fun charge => s!"issue {encode charge}")
  unless confirmed == snapshot ++ issues do
    throw (IO.userError "stale tail")

  let latest : Disk finalSegment 4 Fee := { saved := current.saved 4 }
  let fresh ← requireSome (latest.freshTail finalSegment .active current.writer) "stale"
  readList tape 1 7 (← requireSome (entry.readSeal (both.saved 1)) "old log")
  readList tape 2 7 (← requireSome (entry.readSeal spare) "repaired log")
  readList tape 2 13 fresh

private def recordRun (label directory : String) (exchange : Exchange) : IO Unit := do
  let root : System.FilePath := directory
  IO.FS.createDirAll root
  let operator ← IO.FS.Handle.mk (root / "operator.case") .write
  let caller ← IO.FS.Handle.mk (root / "caller.case") .write
  operator.putStrLn s!"registry2 {label} operator"
  caller.putStrLn s!"registry2 {label} caller"
  let tape := Tape.mk exchange operator caller (← IO.mkRef 0)
  run tape
  tape.note "end" true
  operator.flush
  caller.flush
  IO.println s!"{label}: {← tape.clock.get} events"

end District

def main (args : List String) : IO Unit := do
  match args with
  | ["model", directory] => District.recordRun "model" directory (← District.model)
  | label :: directory :: command :: arguments =>
    unless ["native", "java"].contains label do throw (IO.userError "unknown host")
    let child ← IO.Process.spawn {
      cmd := command, args := arguments.toArray, stdin := .piped, stdout := .piped }
    let request := fun line => do
      child.stdin.putStrLn line
      child.stdin.flush
      return (← child.stdout.getLine).trimAsciiEnd.toString

    try
      District.recordRun label directory request
    finally
      child.stdin.putStrLn "end"
      child.stdin.flush
      unless (← child.wait) == 0 do throw (IO.userError "metadata host failed")
  | _ => throw (IO.userError "expected model DIR or native|java DIR COMMAND [ARGS]")
