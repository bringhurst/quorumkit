/-!
# What does the seventh receipt promise?

Offset six needs seven durable records on every active copy at issue.
A seal can confirm the length. A covering read can confirm the charge.
The host identifies the original segment, writer generation and request.
-/

namespace QuorumKit.Specification.AppendReceipts

def Issued (offset : Nat) (copies : List Nat) (durable : Nat → Nat) : Prop :=
  ∀ copy ∈ copies, offset < durable copy

def Sealed (offset length : Nat) : Prop := offset < length

def Matches {Value : Type} (offset : Nat) (expected : Value) (records : List Value) : Prop :=
  ∀ actual, records[offset]? = some actual → actual = expected

/-- Compare two observations of a charge. Include the original request
and key in the value. A retry can return the same receipt again. -/
def Consistent {Position Value : Type} (request otherRequest : Nat)
    (position otherPosition : Position) (value otherValue : Value) : Prop :=
  (request = otherRequest → position = otherPosition ∧ value = otherValue) ∧
  (position = otherPosition → request = otherRequest ∧ value = otherValue)

/-- At activation, follow one key through the committed parent links.
The successor must inherit the complete list of log IDs and final counts. -/
def Inherits (source installed : List (Nat × Nat)) : Prop := installed = source

def Reachable (path : List (Nat × Nat)) (log offset : Nat) : Prop :=
  ∃ length, (log, length) ∈ path ∧ Sealed offset length

end QuorumKit.Specification.AppendReceipts
