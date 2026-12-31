import QuorumKit.SegmentedLog.History.Publication

/-!
# Can the archive answer a retry after restoring a stopped writer?

Capture every prefix of the partition group's decisions. Reopen it with
any amount of the old log still present. Losing a command after the cut
must fail startup. Losing one before the cut is ordinary truncation.
-/

namespace HistoryTests.SegmentSnapshot
open QuorumKit.SegmentedLog QuorumKit.SegmentedLog.Snapshot
open QuorumKit.SegmentedLog.Batch (Record)

private def first : Segment := ⟨7, 0, 1, 0, 1, [1, 2, 3]⟩
private def second := first.successor 2 2 [2, 3, 4]
private def a : Record := ⟨41, [41], first.address 0⟩
private def b : Record := ⟨42, [42, 0, 255], first.address 1⟩
private def c : Record := ⟨43, [43], second.address 0⟩
private def link := Entry.sealed [a, b] (some second)
private def initial : State := ⟨0, ⟨first, first, []⟩, false⟩
private def stopped : State := ⟨3, ⟨first, first, [b, a]⟩, true⟩
private def final : State := ⟨6, ⟨second, second, [c, b, a]⟩, false⟩
private def log : List Command := [
  ⟨1, .append first 0 a⟩, ⟨2, .append first 1 b⟩, ⟨3, .stop first⟩,
  ⟨4, .roll first link⟩, ⟨5, .append second 0 c⟩, ⟨6, .expire first link⟩]

-- Each disk sends a covering ACK for the three live commits.
private def acknowledged (segment : Segment) (items : List Record) : Writer segment Record :=
  segment.copies.foldl (fun w peer => w.hear ⟨segment, peer, items.length⟩) { issued := items }

example : Run initial log final := by
  have one : initial.book.commit (acknowledged first [a, b]) 0 = some (⟨first, first, [a]⟩, a) := by decide
  have two : (Journal.mk first first [a]).commit (acknowledged first [a, b]) 1 = some (stopped.book, b) := by decide
  have opened : stopped.book.roll first link = some (⟨first, second, [b, a]⟩) := by decide
  have three : (Journal.mk first second [b, a]).commit (acknowledged second [c]) 0 =
      some (⟨first, second, [c, b, a]⟩, c) := by decide
  have trim : (Journal.mk first second [c, b, a]).expire first link = some final.book := by decide

  exact .step (.append rfl one) (.step (.append rfl two) (.step .stop
    (.step (.roll rfl opened) (.step (.append rfl three) (.step (.expire trim) .done)))))

private def cut (n : Nat) := (log.take n).foldlM State.apply initial >>= capture

#guard (List.range (log.length + 1)).all fun n =>
  match cut n with
  | none => false
  | some image =>
    let intact := (List.range (n + 1)).all fun trim => reopen 7 6 image (log.drop trim) == some final
    let short := (List.range image.data.length).all fun size =>
      (reopen 7 6 { image with data := image.data.take size } log).isNone
    intact && short && (n == 6 || (reopen 7 6 image (log.drop (n + 1))).isNone)

-- A late append, a gap, a duplicate and another log must all fail closed.
#guard (do
  let image ← cut 3
  guard (restore image = some stopped)
  guard ((reopen 7 4 image [⟨4, .append first 2 c⟩]).isNone)
  guard ((reopen 7 6 image (log.drop 4)).isNone)
  guard ((reopen 7 6 image (log.take 4 ++ log.drop 3)).isNone)
  guard ((reopen 8 6 image log).isNone)
  guard ((reopen 7 5 image log).isNone)
  let loaded ← reopen 7 6 image log
  guard (loaded.book.live = [c])
  return retry loaded.book.results (some 42) [42, 0, 255]) == some (.committed ⟨7, 1⟩)

-- The byte count and record count still match. Check the request
-- table in log order, including the two expired records at the end.
private def refused (last : Record) : Bool := Id.run do
  let some image := cut 6 | return false
  let data := Batch.frame c ++ Batch.frame b ++ Batch.frame last
  let bad := { final with book.results := [c, b, last] }
  return (restore { image with data }).isNone && (capture bad).isNone

#guard refused { a with request := b.request }
#guard refused { a with position.offset := 1 }
#guard refused { a with position.lineage := 8 }

private def wrong (change : Manifest → Manifest) : Bool := Id.run do
  let some image := cut 6 | return false
  return (restore { image with manifest := change image.manifest }).isNone

#guard wrong fun m => { m with first.writer := 3 }
#guard wrong fun m => { m with active.copies := [2, 2, 4] }
#guard wrong fun m => { m with first.number := 2 }
#guard wrong fun m => { m with active.generation := 8 }
#guard wrong fun m => { m with active.lineage := 8 }
#guard wrong fun m => { m with first.start := 4, active.start := 4 }

-- Write a byte at a time to include every possible short write. A crash
-- between rename and directory sync may leave either manifest in place.
private def publish (image : Image) : List Action :=
  List.replicate image.data.length (.write 1) ++
    [.syncData, .syncDirectory, .writeManifest, .syncManifest, .rename, .syncDirectory,
     .truncate 1, .truncate 2, .truncate 3]

private def installed (image : Image) (steps : List Action) := steps.foldlM (Install.step image) {}

private def survives (old target : Image) (steps : List Action) : Bool :=
  match installed target steps with
  | none => false
  | some s => [false, true].all fun switched => s.restart 7 6 old target log switched == some final

#guard (do
  let old ← cut 0
  let image ← cut 3
  let actions := publish image
  return (List.range (actions.length + 1)).all fun n =>
    let prefixSteps := actions.take n
    survives old image prefixSteps && survives old image (prefixSteps ++ [.fail]) &&
      (installed image (prefixSteps ++ [.fail, .syncDirectory])).isNone) == some true

-- Omit any sync or either file write. The remaining sequence cannot
-- reach truncation. Slot four lives only in the log after this snapshot.
#guard (do
  let image ← cut 3
  let actions := publish image
  let ready := actions.take (image.data.length + 6)
  guard ((List.range ready.length).all fun i => (installed image (ready.eraseIdx i ++ [.truncate 1])).isNone)
  guard ((installed image (actions ++ [.truncate 4])).isNone)
  guard ((installed image (actions ++ [.truncate 2])).isNone)
  guard ((installed image [.write (image.data.length + 1)]).isNone)
  guard ((installed image [.write 0]).isNone)

  -- Pretend the old manifest survived and a faulty host discarded slot
  -- one after rename. Recovery must refuse to skip the missing command.
  let old ← cut 0
  guard ((reopen 7 6 old (log.drop 1)).isNone)
  let s ← installed image (ready.dropLast)
  guard (s.crash old image log false = (old, log))
  guard (s.crash old image log true = (image, log))
  let done ← installed image actions
  return done.crash old image log false) == (do return (← cut 3, log.drop 3))

end HistoryTests.SegmentSnapshot
