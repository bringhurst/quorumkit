import QuorumKit.Sharding.Selection

/-!
# Which district gets key zero?

Split the west district at zero. Key 14 stays on the high side.
Does the key at the cut go with it? Then let group 11 join 2, 5, 7
and 8. With rendezvous, only 11 can take a key from an old group.
-/

open QuorumKit.Sharding

private def showRow (table : Cache 16) (key : Fin 16) : IO Unit := do
  let some row := table.lookup key | throw (IO.userError "missing key")
  IO.println s!"key {key}: group {row.group} owns [{row.arc.start},{row.arc.stop})"

private def splitWest : IO Unit := do
  let west : Arc 16 := ⟨12, 4⟩
  let some (high, low) := west.halve | throw (IO.userError "bad cut")
  let some book := RangeMap.check [⟨high, 9, 2⟩, ⟨low, 10, 2⟩, ⟨⟨4, 12⟩, 8, 1⟩]
    | throw (IO.userError "bad map")

  -- Check a key inside the first half, the cut itself and the first key outside west.
  for key in [14, 0, 4] do
    showRow book.toCache key

-- Fixed synthetic scores let the reader repeat this workload.
private def score (key group : Nat) : Nat :=
  let input := key + 80 * group
  (input * input * 313 + input * 73 + 17) % 1009

private def owners (pick : Fin 80 → Option Nat) : IO (List Nat) := do
  let some groups := (List.finRange 80).mapM pick | throw (IO.userError "no owner")
  return groups

private def report (label : String) (groups old new : List Nat) : IO Unit := do
  -- Both lists follow the same 80 keys. Equal loads can hide a change of owner.
  let moved := (old.zip new).countP fun (previous, current) => previous != current
  let counts := groups.map fun group => new.count group
  IO.println s!"{label}: moved {moved}, loads {counts}"

def main : IO Unit := do
  IO.println "after a split:"
  splitWest

  IO.println "four ranges on two groups:"
  let some map := RangeMap.equal 16 [7, 8, 7, 8] 1 | throw (IO.userError "bad ring")
  for key in [1, 9] do
    showRow map.toCache key

  IO.println "adding a fifth group:"
  let old := [2, 5, 7, 8]
  let new := old ++ [11]
  let some first := RangeMap.equal 80 old 1 | throw (IO.userError "first map")
  let some next := RangeMap.equal 80 new 2 | throw (IO.userError "second map")

  report "arcs" new (← owners fun key => (first.lookup key).map Row.group)
    (← owners fun key => (next.lookup key).map Row.group)
  report "modulo" new (← owners fun key => modulo key.val old)
    (← owners fun key => modulo key.val new)
  report "rendezvous" new (← owners fun key => rendezvous (score key.val) old)
    (← owners fun key => rendezvous (score key.val) new)
