/-!
# Do two readers disagree about the fee book?

Alice brings seven records. Bob brings six. Stop comparing at the end
of Bob's list. A short list can agree with every entry it covers.
Ask the service for a read barrier before claiming freshness.
-/

namespace QuorumKit.HistoryChecks.ReplicatedLog

structure Reading (Entry : Type) where
  reader : Nat
  records : List Entry
  deriving DecidableEq, Repr

structure Conflict where
  first : Nat
  second : Nat
  offset : Nat
  deriving DecidableEq, Repr

variable {Entry : Type} [DecidableEq Entry]

def difference (position : Nat) : List Entry → List Entry → Option Nat
  | first :: left, second :: right =>
    if first = second then difference (position + 1) left right else some position
  | _, _ => none

/-- Compare one ordered history from its first entry. -/
def check (readings : List (Reading Entry)) : Option Conflict :=
  readings.findSome? fun first => readings.findSome? fun second =>
    (difference 0 first.records second.records).map (Conflict.mk first.reader second.reader)

structure Suffix (Entry : Type) where
  reader : Nat
  base : Nat
  records : List Entry

/-- The caller restores the missing prefix from a trusted copy.
A missing or mismatched base leaves the comparison open. -/
def restore (prior : Option (List Entry)) (reading : Suffix Entry) : Option (Reading Entry) := do
  let records ← prior
  guard (records.length = reading.base)
  return ⟨reading.reader, records ++ reading.records⟩

end QuorumKit.HistoryChecks.ReplicatedLog
