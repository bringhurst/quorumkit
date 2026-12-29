import QuorumKit.Sharding.Arc

/-!
# Can Bob use a map with a missing page?

Bob has the entries for [12,4) and [6,8). He can route key 14.
He needs another page for key 5. The service checks for a full
turn before it publishes the map.

A row assigns a range of tokens to a replica group. One group can
serve several ranges. Moving a replica to another host leaves the
map alone. See Chang et al., Bigtable, §§2 and 5.2, for the distinction
between a tablet and the server that handles it.
-/

namespace QuorumKit.Sharding
variable {size : Nat}

/-- The generation belongs to this assignment. The group has its own term. -/
structure Row (size : Nat) where
  arc : Arc size
  group : Nat
  generation : Nat
  deriving DecidableEq, Repr

structure Cache (size : Nat) where
  rows : List (Row size)
  apart : rows.Pairwise (fun first second => ¬ first.arc.overlaps second.arc)

def Cache.check (rows : List (Row size)) : Option (Cache size) :=
  if disjoint : rows.Pairwise (fun first second => ¬ first.arc.overlaps second.arc) then some ⟨rows, disjoint⟩
  else none

def Cache.lookup (cache : Cache size) (key : Fin size) : Option (Row size) :=
  cache.rows.find? (·.arc.contains key)

/-- Follow the rows clockwise from `here` back to `first`. -/
def chain (first here : Fin size) : List (Row size) → Bool
  | [] => decide (here = first)
  | row :: rest => decide (here = row.arc.start) && chain first row.arc.stop rest

def closed : List (Row size) → Bool
  | [] => false
  | row :: rest => chain row.arc.start row.arc.stop rest

/-- A complete partition of the token space. The service commits this map. -/
structure RangeMap (size : Nat) extends Cache size where
  complete : closed rows

def RangeMap.check (rows : List (Row size)) : Option (RangeMap size) := do
  let table ← Cache.check rows
  if complete : closed table.rows then some ⟨table, complete⟩ else none

end QuorumKit.Sharding
