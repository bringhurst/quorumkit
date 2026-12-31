import QuorumKit.SegmentedLog.History.Reclamation

/-!
# Can the archive reclaim its disk while Bob reads file 1042?

Bob reads from disk 3. The repair worker copies it to disk 4. Lose a
report after retirement, then cut power on both sides of the command
that moves the log start. Retry Alice's correction after deleting data.
-/

namespace HistoryTests.Reclamation
open QuorumKit.SegmentedLog QuorumKit.SegmentedLog.Retention QuorumKit.SegmentedLog.Host
open QuorumKit.SegmentedLog.Batch (Record)

private def source : Segment := ⟨7, 0, 1, 0, 1, [1, 2, 3]⟩
private def next := source.successor 2 2 [2, 3, 4]
private def a : Record := ⟨41, [41], source.address 0⟩
private def b : Record := ⟨42, [42, 0, 255], source.address 1⟩
private def c : Record := ⟨43, [43], next.address 0⟩
private def link := Entry.sealed [a, b] (some next)
private def spare : Target := ⟨source, 4, 0⟩
private def old : Target := ⟨source, 3, 2⟩

private def start : Option Replica := do
  let image ← Snapshot.capture ⟨5, ⟨source, next, [c, b, a]⟩, false⟩
  boot 7 ⟨image, [], 5⟩

-- Disk 3 has a record past the seal. Disk 4 must never publish it.
private def store : Copies source where
  directory := { records := [a, b] }
  files peer := do
    guard (peer ∈ source.copies)
    let data := if peer = 3 then [a, b, c] else [a, b]
    return { image := ⟨source, 0, peer, data⟩, incarnation := 1 }

private def move : Option (List Record) := do
  let r ← start
  let (reading, bob) ← store.pin r 3 .consumer
  let (both, repair) ← reading.pin r 3 .repair
  guard (both.saved r bob spare).isNone
  guard (both.publish r spare).isNone
  guard (both.retire ⟨source, 3, 0⟩).isNone

  -- The spare needs a durable file before it can replace a member.
  let copied ← both.saved r repair spare
  let disk ← copied.inspect 4
  guard (disk.image.saved = [a, b])
  let damaged := copied.put 4 (some { disk with image.saved := [a] })
  guard (damaged.publish r spare).isNone
  let added ← copied.publish r spare
  guard (added.publish r spare).isNone
  guard (added.retire ⟨source, 3, 0⟩).isNone
  let retired ← added.retire ⟨source, 3, 1⟩
  guard (retired.pin r 3 .consumer).isNone

  -- A pin still protects a retired disk. Drop the last report after
  -- both closes. A decision made with three copies cannot stand in for it.
  guard (retired.erase r old).isNone
  let copying ← retired.release bob
  guard (copying.erase r old).isNone
  let idle ← copying.release repair
  guard ((idle.put 4 none).erase r old).isNone
  guard (idle.erase r ⟨source, 3, 1⟩).isNone
  guard ((idle.put 3 (some disk)).erase r old).isNone

  let done ← idle.erase r old
  guard (done.files 3).isNone
  let current ← done.inspect 4
  done.directory.fetch current.image

#guard move == some [a, b]

private def expire : Option (Outcome × Read Record × Read Record) := do
  let r ← start
  let (reading, bob) ← store.pin r 3 .consumer
  let (both, repair) ← reading.pin r 3 .repair
  let target : Target := ⟨source, 3, 0⟩
  let staged ← both.saved r repair spare

  let pending ← r.step 7 (.deliver ⟨6, .expire source link⟩)
  let earlier ← pending.step 7 (.restart false)
  guard (store.erase earlier target).isNone
  guard (store.pin earlier 3 .consumer).isSome

  -- A saved trim has no application callback yet. Recovery must apply
  -- it before serving an old open request or a delayed repair completion.
  let synced ← pending.step 7 .saved
  guard (store.pin synced 3 .consumer).isNone
  guard (store.erase synced target).isNone
  let recovered ← synced.step 7 (.restart false)
  guard (recovered = (← synced.step 7 .apply))
  guard (both.pin recovered 3 .consumer).isNone
  guard (both.saved recovered repair spare).isNone
  guard (staged.publish recovered spare).isNone

  let held ← both.release repair
  guard (held.erase recovered target).isNone
  let idle ← held.release bob
  let done ← idle.erase recovered target
  guard (done.files 3).isNone

  let book := (← boot 7 recovered.disk).state.book
  let pages : List (Page Record) := [⟨next, [c], none⟩]
  return (retry book.results (some 42) b.value, read book.first pages 1 1, read book.first pages 2 1)

#guard expire == some (.committed ⟨7, 1⟩, .expired 2, .records [c])

-- A late completion and a late close name the same old pin. Neither
-- gives the new process permission to release its own source file.
private def stale : Option Bool := do
  let r ← start
  let (copying, first) ← store.pin r 3 .repair
  let restarted ← copying.restart 3
  let (again, second) ← restarted.pin r 3 .repair
  let held ← again.release first
  guard (held.saved r first spare).isNone
  return (held.saved r second spare).isSome

#guard stale == some true

-- Another generation has a complete journal and the same offsets. A
-- delayed repair from the old generation cannot add a file to it.
private def other : Option Host.Replica := do
  let book := Journal.mk { source with generation := 2 } { next with generation := 2 } [c, b, a]
  let image ← Snapshot.capture ⟨5, book, false⟩
  boot 7 ⟨image, [], 5⟩

#guard (do
  let (copying, token) ← store.pin (← start) 3 .repair
  return (copying.saved (← other) token spare).isNone) == some true

#guard (do
  let (copying, token) ← store.pin (← start) 3 .repair
  let staged ← copying.saved (← start) token spare
  return (staged.publish (← other) spare).isNone) == some true

-- Start on segment zero. A directory for segment one can arrive before
-- the partition installs its writer, or name the wrong writer entirely.
private def laterFiles : Copies next where
  directory := { records := [c] }
  files peer := if peer = 3 then some ⟨⟨next, 0, 3, [c]⟩, 1, 0, []⟩ else none

private def early (active : Segment) : Option Host.Replica := do
  let image ← Snapshot.capture ⟨5, ⟨source, active, [c, b, a]⟩, false⟩
  boot 7 ⟨image, [], 5⟩

#guard (do
  let r ← early source
  return (laterFiles.pin r 3 .consumer).isNone) == some true
#guard (do
  let r ← early { next with writer := 3 }
  return (laterFiles.pin r 3 .repair).isNone) == some true
#guard (do
  let r ← early next
  return (laterFiles.pin r 3 .consumer).isSome) == some true

end HistoryTests.Reclamation
