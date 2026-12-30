import QuorumKit.Placement.Selection

/-!
# Does adding D move any of the 256 groups?

Each group has eight bytes on A, B and C. Give C a second ticket.
Then try giving every existing copy a head start. Measure both changes
when D joins and again when A leaves.
-/

open QuorumKit.Placement

private def pool : List Store :=
  [⟨1, ⟨1, 1, 1, false⟩, 8, 1⟩, ⟨2, ⟨2, 1, 2, false⟩, 8, 1⟩,
   ⟨3, ⟨3, 1, 3, false⟩, 8, 2⟩, ⟨4, ⟨4, 1, 4, false⟩, 8, 1⟩]

private def draw (group store ticket : Nat) : Nat :=
  let seed := (hash (41, group, store, ticket)).toNat
  (randNat (mkStdGen seed) 0 4294967295).1

private def policy : Policy := ⟨3, 3, 3, 8⟩

private def run (name : String) (score : Nat → List Nat → Store → Nat) : IO Unit := do
  let mut previous := List.replicate 256 [1, 2, 3]
  for (event, inventory) in [("add D", pool), ("lose A", pool.drop 1)] do
    let mut assignments := #[]
    let mut writers := []
    let mut moved := 0

    -- Start every draw with the same free space. This measures the ranking
    -- without letting an earlier placement fill the busiest disk.
    for (old, group) in previous.zipIdx do
      let .ok (writer :: rest) := select policy inventory (score group old)
        | throw (IO.userError "no placement")

      let ids := (writer :: rest).map Store.id
      moved := moved + policy.bytes * (ids.filter (· ∉ old)).length
      assignments := assignments.push ids
      writers := writer.id :: writers

    previous := assignments.toList
    let counts := fun ids : List Nat => pool.map fun store => ids.count store.id
    IO.println s!"{name}, {event}: writers {counts writers}, copies {counts previous.flatten}, moved {moved} bytes"

def main : IO Unit := do
  run "random" fun group _ => rank (draw group) false
  run "weighted" fun group _ => rank (draw group) true

  -- Each draw fits in 32 bits. Bit 32 puts every old copy ahead of a new one.
  run "local" fun group old store =>
    rank (draw group) true store + if store.id ∈ old then 2^32 else 0
