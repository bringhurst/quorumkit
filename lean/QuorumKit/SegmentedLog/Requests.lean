import QuorumKit.SegmentedLog.Active

/-!
# What if Bob reconnects after losing the reply?

Sequence 1 on the new connection might mean a new request. Look up the
stable request ID before allocating a position. Save that ID, the payload
and the original position together. Include them in every snapshot.
-/

namespace QuorumKit.SegmentedLog

/-- A log ID and a zero-based record offset from the start of that log.
Rolling or deleting a segment never resets the offset. -/
structure Address where
  lineage : Nat
  offset : Nat
  deriving DecidableEq, Repr

/-- A frame counts from the first record in its own segment. -/
def Segment.address (segment : Segment) (index : Nat) : Address :=
  ⟨segment.lineage, segment.start + index⟩

/-- All callers share a request ID space for the life of this log. -/
structure AppendRecord (Value : Type) where
  request : Nat
  value : Value
  position : Address
  deriving DecidableEq, Repr

inductive Outcome where
  | committed (position : Address)
  | unknown
  | conflict
  deriving DecidableEq, Repr

variable {Value : Type} [DecidableEq Value]

/-- Reopen the latest committed image before retrying. A missing entry
alone proves no outcome. -/
def retry (records : List (AppendRecord Value)) (request : Option Nat) (value : Value) : Outcome :=
  match request.bind (fun number => records.find? (·.request == number)) with
  | none => .unknown
  | some item => if item.value = value then .committed item.position else .conflict

/-- Only a new request can consume a new position. Apply this check and
the append in a single serialized update at the current owner. -/
def record (records : List (AppendRecord Value)) (item : AppendRecord Value) :
    Option (List (AppendRecord Value)) :=
  if records.any (fun saved => saved.request == item.request || saved.position == item.position) then none
  else some (item :: records)

end QuorumKit.SegmentedLog
