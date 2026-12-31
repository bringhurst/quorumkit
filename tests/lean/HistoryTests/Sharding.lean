import QuorumKit.Sharding.History

/-!
# Which child should Bob ask?

A charge at 14 stays on the high side of the cut. Key zero goes to the
second child. Check both lookups and try giving zero to both of them.
-/

namespace HistoryTests.Sharding
open QuorumKit.Sharding

private def west : Row 16 := ⟨⟨12, 4⟩, 7, 1⟩
private def rest : Row 16 := ⟨⟨4, 12⟩, 8, 1⟩
private def high : Row 16 := ⟨⟨12, 0⟩, 9, 2⟩
private def low : Row 16 := ⟨⟨0, 4⟩, 10, 2⟩

example : west.arc.halve = some (high.arc, low.arc) := by decide
example : high.arc.join low.arc = some west.arc := by decide
example : (Arc.mk (15 : Fin 16) 0).halve = none := by decide
example : (Arc.mk (0 : Fin 16) 0).halve = some (⟨0, 8⟩, ⟨8, 0⟩) := by decide

-- An edit can split a full turn in half. A cut at an arbitrary key
-- still works for a range query and fails the directory edit check.
example : Native.halves 0 0 0 0x8000000000000000 0x8000000000000000 0 := by decide
example : Native.halves 0xfffffffffffffffc 4 0xfffffffffffffffc 0 0 4 := by decide
example : ¬ Native.halves 1042 1046 1042 1043 1043 1046 := by decide
example : ¬ Native.halves 1042 1046 1042 1044 1045 1046 := by decide
example : ¬ Native.halves 0 0 0 0 0 0 := by decide

private def page : Cache 16 := ⟨[west], by decide⟩
private def book : RangeMap 16 := ⟨⟨[high, low, rest], by decide⟩, by decide⟩

private def gap : Index 16 := ⟨⟨[low, ⟨⟨8, 12⟩, 5, 1⟩], by decide⟩, by decide⟩
private def ring : Index 16 := ⟨book.toCache, by decide⟩

example : gap.lookup 7 = none := by decide
example : gap.overlaps ⟨10, 0⟩ = [⟨⟨8, 12⟩, 5, 1⟩] := by decide
example : ring.lookup 15 = some high := by decide
example : ring.overlaps ⟨10, 14⟩ = [high, rest] := by decide
example : (Arc.mk (⟨2^64 - 1, by decide⟩ : Fin (2^64)) 1).within ⟨0, 0⟩ := by decide

example : page.lookup 4 = none := by decide
example : page.lookup 14 = some west := by decide
example : book.lookup 14 = some high := by decide
example : book.lookup 0 = some low := by decide
example : book.lookup 4 = some rest := by decide
example : (Cache.check (size := 16) []).isSome := by decide
example : (RangeMap.check [west]).isNone := by decide
example : (RangeMap.check [west, rest]).isSome := by decide
example : (RangeMap.check [rest, low, high]).isNone := by decide
example : (Cache.check [high, west]).isNone := by decide
example : (Cache.check [west, west]).isNone := by decide

-- Closing both ends assigns zero twice.
private def closedEnd (row : Row 16) (key : Fin 16) : Bool :=
  row.arc.contains key || decide (key = row.arc.stop)

example : closedEnd high 0 ∧ closedEnd low 0 ∧ high ≠ low := by decide

private def uneven : Partition 16 := ⟨3, by decide, by decide⟩
private def whole : Partition (2^64) := ⟨1, by decide, by decide⟩

example : uneven.arc ⟨0, by decide⟩ = ⟨0, 6⟩ := by decide
example : uneven.arc ⟨1, by decide⟩ = ⟨6, 11⟩ := by decide
example : uneven.arc ⟨2, by decide⟩ = ⟨11, 0⟩ := by decide
example : (whole.arc ⟨0, by decide⟩).width = 2^64 := by
  rw [Partition.width]
  simp [whole]

example : (RangeMap.equal 16 [7, 8, 9, 10] 1).isSome := by decide
example : (RangeMap.equal 16 [7, 8, 9] 1).isNone := by decide
example : (RangeMap.equal 16 [] 1).isNone := by decide
example : (RangeMap.equal 0 [7] 1).isNone := by decide

-- Two nonadjacent ranges can share one replica group.
private def owners := RangeMap.equal 16 [7, 8, 7, 8] 1

example : (owners.bind (·.lookup 1)) = some ⟨⟨0, 4⟩, 7, 1⟩ := by decide
example : (owners.bind (·.lookup 9)) = some ⟨⟨8, 12⟩, 7, 1⟩ := by decide
example : (owners.bind (·.lookup 6)) = some ⟨⟨4, 8⟩, 8, 1⟩ := by decide

example : rendezvous (fun _ => 7) [3, 1, 2] = some 1 := by decide
example : rendezvous (fun _ => 7) [2, 3, 1] = some 1 := by decide
example : rendezvous (fun _ => 7) [] = none := by decide
example : modulo 14 [] = none := by decide

end HistoryTests.Sharding
