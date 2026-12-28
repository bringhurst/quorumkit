import QuorumKit.SegmentedLog.Active

/-!
# What if Bo reconnects after losing the reply?

Sequence 1 on the new connection might mean a new order. Look up the
stable order ID before allocating a position. Save the order, payload
and original position with the sale. Include them in every snapshot.
-/

namespace QuorumKit.SegmentedLog

structure Address where
  lineage : Nat
  segment : Nat
  offset : Nat
  deriving DecidableEq, Repr

def Segment.address (segment : Segment) (offset : Nat) : Address :=
  ⟨segment.lineage, segment.number, offset⟩

structure Sale (Value : Type) where
  order : Nat
  value : Value
  position : Address
  deriving DecidableEq, Repr

inductive Outcome where
  | receipt (position : Address)
  | unknown
  | conflict
  deriving DecidableEq, Repr

variable {Value : Type} [DecidableEq Value]

/-- The result table is part of the committed image. Reopen the latest
complete image before retrying. A missing entry alone proves no outcome. -/
def retry (sales : List (Sale Value)) (order : Option Nat) (value : Value) : Outcome :=
  match order.bind (fun number => sales.find? (·.order == number)) with
  | none => .unknown
  | some sale => if sale.value = value then .receipt sale.position else .conflict

/-- Only a new order can consume a new position. Apply this check and
the append in a single serialized update at the current owner. -/
def record (sales : List (Sale Value)) (sale : Sale Value) : Option (List (Sale Value)) :=
  if sales.any (fun saved => saved.order == sale.order || saved.position == sale.position) then none
  else some (sale :: sales)

end QuorumKit.SegmentedLog
