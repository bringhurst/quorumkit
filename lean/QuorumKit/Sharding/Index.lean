import QuorumKit.Sharding.Map

/-!
# Which end follows the key?

Sort the rows by exclusive end. Look for the first end past the key.
If the search reaches the end of the table, try the first row. A gap
in a cache can still leave the key with no owner.
-/

namespace QuorumKit.Sharding
variable {size : Nat}

def Arc.xorContains (arc : Arc size) (key : Fin size) : Bool :=
  let parity := Bool.xor (decide (arc.start < arc.stop)) (decide (key < arc.start))
  !(Bool.xor parity (decide (key < arc.stop)))

structure Index (size : Nat) extends Cache size where
  ordered : rows.Pairwise (fun a b => a.arc.stop < b.arc.stop)

def Index.candidate (index : Index size) (key : Fin size) : Option (Row size) :=
  (index.rows.find? (fun row => key < row.arc.stop)).or index.rows.head?

def Index.lookup (index : Index size) (key : Fin size) : Option (Row size) := do
  let row ← index.candidate key
  if row.arc.xorContains key then some row else none

def Index.overlaps (index : Index size) (query : Arc size) : List (Row size) :=
  index.rows.filter fun row => query.overlaps row.arc

end QuorumKit.Sharding
