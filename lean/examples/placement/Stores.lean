import QuorumKit.Placement.Selection

/-!
# Does a second ticket make C the writer more often?

Try 256 groups on four hosts. C has twice the weight. Give each
store one draw, then let C use its better draw. Count writers and
all assignments separately. Each group still needs three zones.
-/

open QuorumKit.Placement

private def pool : List Store :=
  [⟨1, ⟨1, 1, 1, false⟩, 8, 1⟩, ⟨2, ⟨2, 1, 2, false⟩, 8, 1⟩,
   ⟨3, ⟨3, 1, 3, false⟩, 8, 2⟩, ⟨4, ⟨4, 1, 4, false⟩, 8, 1⟩]

private def draw (group store ticket : Nat) : Nat :=
  let seed := (hash (41, group, store, ticket)).toNat
  (randNat (mkStdGen seed) 0 4294967295).1

def main : IO Unit := do
  for weighted in [false, true] do
    let mut writers := []
    let mut copies := []

    -- Start every draw with the same free space. This measures the ranking
    -- without letting an earlier placement fill the busiest disk.
    for group in List.range 256 do
      let score := rank (draw group) weighted
      let .ok (writer :: rest) := select ⟨3, 3, 3, 8⟩ pool score
        | throw (IO.userError "no placement")

      writers := writer.id :: writers
      copies := (writer :: rest).map Store.id ++ copies

    let kind := if weighted then "weighted" else "random"
    let counts := fun ids : List Nat => pool.map fun store => ids.count store.id
    IO.println s!"{kind}: writers {counts writers}, copies {counts copies}"
