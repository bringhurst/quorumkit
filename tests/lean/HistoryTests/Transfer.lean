import QuorumKit.AtomicCommit.History.TwoPhase
import QuorumKit.Sharding.History.Transfer

/-!
# Do disjoint edits have to wait for each other?

Give each of eight groups two keys. Reserve the first and fifth rows.
Their neighbors differ too. Finish both splits from the same starting
version. A fresh request with that old version has to start over.
-/

namespace HistoryTests.Transfer
open QuorumKit.Sharding QuorumKit.AtomicCommit

/-- Use the transaction journal for the map decision. At publication
all groups in the reserved roster must have prepared their rows. -/
theorem prepared {task : Task 16} {journal : QuorumKit.AtomicCommit.History.Journal}
    {transaction : Transaction} {version : Nat}
    (safe : QuorumKit.AtomicCommit.History.Safe transaction journal)
    (publish : task.advance version (.publish ⟨transaction.id, transaction.groups,
      journal.decision == some .commit⟩) = some (.published version)) :
    ∀ group ∈ task.groups, (journal.part group).vote = some .prepared := by
  have same := (QuorumKit.Sharding.History.published publish).2.2
  simp only [Command.publish.injEq, Decision.mk.injEq, beq_iff_eq] at same
  rw [← same.2.1]
  exact safe.ready same.2.2

private def first : Row 16 := ⟨⟨0, 2⟩, 1, 1⟩
private def fifth : Row 16 := ⟨⟨8, 10⟩, 5, 1⟩
private def rows : List (Row 16) :=
  [first, ⟨⟨2, 4⟩, 2, 1⟩, ⟨⟨4, 6⟩, 3, 1⟩, ⟨⟨6, 8⟩, 4, 1⟩,
   fifth, ⟨⟨10, 12⟩, 6, 1⟩, ⟨⟨12, 14⟩, 7, 1⟩, ⟨⟨14, 0⟩, 8, 1⟩]

private def west : Edit 16 := ⟨90, 0, [first], [⟨⟨0, 1⟩, 1, 2⟩, ⟨⟨1, 2⟩, 9, 2⟩]⟩
private def east : Edit 16 := ⟨91, 0, [fifth], [⟨⟨8, 9⟩, 5, 2⟩, ⟨⟨9, 10⟩, 10, 2⟩]⟩

private def finish (book : Directory 16) (operation : Nat) : Option (Directory 16) := do
  let task ← book.lookup operation
  let stopped ← book.apply operation .freeze
  let sealedBook ← stopped.apply operation (.seal [41, 42])
  guard (sealedBook.apply operation (.verify [41])).isNone
  guard (sealedBook.apply operation .abort).isNone

  let copied ← sealedBook.apply operation (.verify [41, 42])
  guard (copied.apply operation (.publish ⟨operation, task.groups, false⟩)).isNone
  guard (copied.apply operation (.publish ⟨operation, [], true⟩)).isNone
  let published ← copied.apply operation (.publish ⟨operation, task.groups, true⟩)
  published.apply operation .activate

private def race (left right : Edit 16) : Option (List (Row 16)) := do
  let table ← RangeMap.check rows
  let book : Directory 16 := { table }
  let one ← book.reserve left
  guard (one.reserve { right with operation := left.operation }).isNone
  let both ← one.reserve right

  let original ← left.sources.head?
  let changed ← finish both left.operation
  guard (changed.mayDrop left.operation original)
  guard (changed.reserve { right with operation := 92 }).isNone
  let completed ← finish changed right.operation
  guard (!completed.mayDrop left.operation original)
  guard (completed.apply left.operation .activate).isNone
  guard (completed.apply left.operation .abort).isNone
  return completed.table.rows

#guard (race west east).map List.length == some 10
#guard race west east == race east west

end HistoryTests.Transfer
