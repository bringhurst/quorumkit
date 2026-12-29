import QuorumKit.SegmentedLog.History.Snapshot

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

-- Supply a covering ACK from each disk to witness the three live commits.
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

end HistoryTests.SegmentSnapshot
