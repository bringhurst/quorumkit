import QuorumKit.Placement.Check

/-!
# Which three of six disks can hold the log?

Two disks share a host, two hosts share a rack and two racks share
a zone. Remove any combination of disks. Then mark hosts down and
run out of space on individual disks.
-/

open QuorumKit.Placement

private def hosts : List Host :=
  [⟨1, 1, 1, false⟩, ⟨1, 1, 1, false⟩, ⟨2, 1, 1, false⟩,
   ⟨3, 2, 1, false⟩, ⟨4, 1, 2, false⟩, ⟨5, 1, 3, false⟩]

private def inventory (present full down : Nat) : List Store :=
  hosts.zipIdx.filterMap fun (host, storeId) =>
    if present.testBit storeId then
      some ⟨storeId, { host with maintenance := down.testBit (host.id - 1) },
        if full.testBit storeId then 7 else 8, storeId % 3 + 1⟩
    else none

private def showPick (policy : Policy) (pool : List Store) (score : Store → Nat) : String :=
  match select policy pool score with
  | .ok stores => String.intercalate "," (stores.map fun store => toString store.id)
  | .error _ => "-"

private def accepted (policy : Policy) (pool : List Store) : String := Id.run do
  let mut answers := []

  -- Try all twenty triples, including IDs missing from this inventory.
  for a in List.range 6 do
    for b in List.range a do
      for c in List.range b do
        if let .ok stores := check policy pool [c, b, a] then
          answers := String.intercalate "," (stores.map fun store => toString store.id) :: answers

  return if answers.isEmpty then "-" else String.intercalate ":" answers

def main : IO Unit := do
  let mut cases := (List.range 63).map (·, 0, 0)
  for full in List.range 64 do
    for down in List.range 32 do
      cases := (63, full, down) :: cases

  for (present, full, down) in cases do
    let pool := inventory present full down
    let draw := fun storeId ticket => (hash (41, present, full, down, storeId, ticket)).toNat
    for (racks, zones) in [(1, 1), (3, 2), (3, 3)] do
      let policy : Policy := ⟨3, racks, zones, 8⟩
      let run := fun weighted => showPick policy pool (rank draw weighted)
      let nearby := showPick policy pool fun store =>
        rank draw true store + if store.id < 3 then 2^64 else 0
      IO.println s!"{present} {full} {down} {racks} {zones} {run false} {run true} {nearby} {accepted policy pool}"
