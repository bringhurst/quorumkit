/-!
# Had every replica saved the record when the writer reported success?

Cut the ACK tape at issue. Later saves can make every final list agree.
Keep a hole in that tape separate from a complete tape with no ACK
from the last disk. Check the read and the seal independently.
-/

namespace QuorumKit.HistoryChecks.AppendResults

structure Stream where
  segment : Nat
  generation : Nat
  deriving DecidableEq, Repr

structure Ack where
  stream : Stream
  copy : Nat
  length : Nat
  deriving DecidableEq, Repr

structure Issue where
  stream : Stream
  copies : List Nat
  offset : Nat
  received : List Ack
  gap : Bool := false
  deriving DecidableEq, Repr

inductive Result where
  | pass | malformed | missing
  | behind (copy length : Nat)
  deriving DecidableEq, Repr

/-- Reordered or repeated messages cannot lower the durable count.
The host records authenticated ACKs received by this writer. -/
def Issue.durable (issue : Issue) (copy : Nat) : Nat :=
  issue.received.foldl (fun count reply =>
    if reply.stream = issue.stream ∧ reply.copy = copy then max count reply.length else count) 0

def Issue.valid (issue : Issue) : Bool := decide (issue.copies ≠ [] ∧ issue.copies.Nodup)

def checkIssue (issue : Issue) : Result :=
  if !issue.valid then .malformed
  else if issue.gap then .missing
  else match issue.copies.find? (fun copy => issue.durable copy ≤ issue.offset) with
    | some copy => .behind copy (issue.durable copy)
    | none => .pass

def checkSeal (offset length : Nat) : Bool := decide (offset < length)

/-- A short read leaves the record unseen. A covering read must match. -/
def checkRead {Value : Type} [DecidableEq Value] (offset : Nat) (expected : Value)
    (records : List Value) : Option Bool :=
  records[offset]?.map (· == expected)

structure RecordedAppend (Position Value : Type) where
  request : Nat
  position : Position
  value : Value
  deriving Repr, DecidableEq

/-- Resolve the original positions through the committed lineage first. -/
def conflict {Position Value : Type} [DecidableEq Position] [DecidableEq Value]
    (records : List (RecordedAppend Position Value)) : Option (RecordedAppend Position Value × RecordedAppend Position Value) :=
  records.findSome? fun first => records.findSome? fun second =>
    if (first.request = second.request ∨ first.position = second.position) ∧ first ≠ second then
      some (first, second)
    else none

/-- The recorder walks the committed links for one key. A missing page
leaves the comparison open. Compare both log names and seal lengths. -/
def checkPath (source installed : Option (List (Nat × Nat))) : Option Bool := do
  let expected ← source
  let inherited ← installed
  return inherited == expected

def checkPosition (path : List (Nat × Nat)) (log offset : Nat) : Bool :=
  path.any fun tip => tip.1 == log && checkSeal offset tip.2

end QuorumKit.HistoryChecks.AppendResults
