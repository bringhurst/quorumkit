import QuorumKit.Sharding.Map

/-!
# Which side of each cut owns the boundary key?

Print one row per arc. The Python check walks the keys and builds a
set for each row. The last key of a 64-bit ring should lead to zero.
-/

open QuorumKit.Sharding

private def pair {size : Nat} (arc other : Arc size) : Nat :=
  (arc.overlaps other).toNat + 2 * (arc.within other).toNat + 4 * (arc.adjacent other).toNat

private def children {size : Nat} (arc : Arc size) : Option (Arc size × Arc size) → String
  | none => "-"
  | some (left, right) =>
    if left.join right = some arc then
      s!"{left.start}:{left.stop}:{right.start}:{right.stop}"
    else "invalid"

private def check {size : Nat} (keys : List (Fin size)) : IO Unit := do
  let arcs := keys.flatMap fun start => keys.map fun stop => Arc.mk start stop

  for arc in arcs do
    let hits := String.join (keys.map fun key => toString (arc.contains key).toNat)
    let cuts := keys.map fun key => children arc (arc.split key)
    let pairs := String.join (arcs.map fun other => toString (pair arc other))

    let header := s!"{size} {arc.start} {arc.stop} {arc.width} {hits}"
    IO.println s!"{header} {children arc arc.halve} {pairs} {String.intercalate " " cuts}"

def main : IO Unit := do
  check (List.finRange 2)
  check (List.finRange 16)
  check (size := 2^64) [0, 1, 2, 2^63 - 1, 2^63, 2^64 - 2, 2^64 - 1]
