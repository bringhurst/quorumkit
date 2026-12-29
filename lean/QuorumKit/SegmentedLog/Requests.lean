import QuorumKit.SegmentedLog.Active

/-!
# What if Bob reconnects after losing the reply?

Sequence 1 on the new connection might mean a new request. Look up the
stable request ID before allocating a position. Save that ID, the payload and
the original position together. Include them in every snapshot.
-/

namespace QuorumKit.SegmentedLog

structure Address where
  lineage : Nat
  segment : Nat
  offset : Nat
  deriving DecidableEq, Repr

def Segment.address (segment : Segment) (offset : Nat) : Address :=
  ⟨segment.lineage, segment.number, offset⟩

structure Charge (Value : Type) where
  request : Nat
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
def retry (charges : List (Charge Value)) (request : Option Nat) (value : Value) : Outcome :=
  match request.bind (fun number => charges.find? (·.request == number)) with
  | none => .unknown
  | some charge => if charge.value = value then .receipt charge.position else .conflict

/-- Only a new request can consume a new position. Apply this check and
the append in a single serialized update at the current owner. -/
def record (charges : List (Charge Value)) (charge : Charge Value) : Option (List (Charge Value)) :=
  if charges.any (fun saved => saved.request == charge.request || saved.position == charge.position) then none
  else some (charge :: charges)

end QuorumKit.SegmentedLog
