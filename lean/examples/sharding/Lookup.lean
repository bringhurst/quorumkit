import QuorumKit.Sharding.History.Index

/-!
# Which end owns 14?

The C++ index in api/cpp/examples/sharding/lookup.cpp uses the exclusive
end as its map key. Use the same five maps here. A missing iterator gives
`none`. A match gives the end of the winning row, including zero.
-/

open QuorumKit.Sharding

private def atEnd (start stop : Fin 16) : Row 16 := ⟨⟨start, stop⟩, 0, 0⟩

private def cases : List (Index 16) := [
  ⟨⟨[], by decide⟩, by decide⟩,
  ⟨⟨[atEnd 0 0], by decide⟩, by decide⟩,
  ⟨⟨[atEnd 8 0, atEnd 0 4, atEnd 4 8], by decide⟩, by decide⟩,
  ⟨⟨[atEnd 0 4, atEnd 8 12], by decide⟩, by decide⟩,
  ⟨⟨[atEnd 12 4, atEnd 6 8], by decide⟩, by decide⟩]

example (index : Index 16) (key : Fin 16) :
    (index.lookup key).map (·.arc.stop) = (index.toCache.lookup key).map (·.arc.stop) := by
  rw [Index.lookup_eq]

def main : IO Unit := do
  let keys := List.finRange 16
  for index in cases do
    for start in keys do
      unless index.lookup start == index.toCache.lookup start do
        throw (IO.userError s!"wrong owner at {start}")

      for stop in keys do
        let query : Arc 16 := ⟨start, stop⟩
        let scan := index.rows.filter fun row =>
          keys.any fun key => query.contains key && row.arc.contains key
        unless index.overlaps query == scan do
          throw (IO.userError s!"wrong rows for [{start},{stop})")

  IO.println "All keys and ranges agree on five maps."
