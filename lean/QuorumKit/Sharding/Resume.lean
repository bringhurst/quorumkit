import QuorumKit.Sharding.Lineage

/-!
# Where should a consumer resume after a range splits?

A checkpoint names the next unread offset in one log. A child starts at
zero in a new log. First read the rest of the parent, then each later
log on the key's path. After a merge, take only the branch for that key.

Use one committed map and a read barrier for the active log. A sealed
length never changes. The host keeps the saved results for the lifetime
of each log, including ancestors whose data has expired.
-/

namespace QuorumKit.Sharding

structure Checkpoint where
  log : Nat
  offset : Nat
  deriving DecidableEq, Repr

/-- Read the half-open interval `[start, stop)` in `log`. A request for
an empty interval needs no disk access, even after the log expires. -/
structure Window where
  log : Nat
  start : Nat
  stop : Nat
  deriving DecidableEq, Repr

def Window.whole (tip : LogEnd) : Window := ⟨tip.1, 0, tip.2⟩

/-- A cursor at the end of a parent is valid. One past it would skip
records in a different log. Reject it along with unknown log IDs. -/
def Checkpoint.plan (cursor : Checkpoint) : List LogEnd → Option (List Window)
  | [] => none
  | (log, count) :: rest =>
    if log = cursor.log then
      if cursor.offset ≤ count then some (⟨log, cursor.offset, count⟩ :: rest.map Window.whole)
      else none
    else cursor.plan rest

variable {size : Nat} {Value : Type}

def Range.resume (source : Range size) (key : Fin size) (cursor : Checkpoint) :
    Option (List Window) := do
  guard (source.keys.contains key)
  cursor.plan (source.finish.path key)

/-- Only a complete read can advance to the next log. The host reports
expiration separately and retries an unavailable copy at the same cursor. -/
def Window.collect (fetch : Window → Option (List Value)) : List Window → Option (List Value)
  | [] => some []
  | window :: rest => do
    guard (window.start ≤ window.stop)
    let count := window.stop - window.start
    let records ← if count = 0 then some [] else fetch window
    guard (records.length = count)
    return records ++ (← collect fetch rest)

/-- The lookup is for one key and request ID at the given log ID. An
unavailable table must stop admission, even on a new connection. -/
inductive Lookup (Value : Type) where
  | unavailable
  | absent
  | saved (offset : Nat) (payload : Value)
  deriving DecidableEq, Repr

inductive Retry where
  | unknown
  | fresh
  | committed (log offset : Nat)
  | conflict
  deriving DecidableEq, Repr

/-- Consult the oldest result first. The same key and request ID cannot
consume a slot in the child once a parent has saved its position. -/
def search [DecidableEq Value] (lookup : Nat → Lookup Value) (payload : Value) : List LogEnd → Retry
  | [] => .fresh
  | (log, count) :: rest =>
    match lookup log with
    | .unavailable => .unknown
    | .absent => search lookup payload rest
    | .saved offset prior =>
      if count ≤ offset then .unknown
      else if prior = payload then .committed log offset else .conflict

/-- Recheck the key at the current owner before consulting any table.
The caller has to check the assignment epoch and term on arrival. -/
def Range.retry [DecidableEq Value] (source : Range size) (key : Fin size) (request : Nat)
    (payload : Value) (lookup : Fin size → Nat → Nat → Lookup Value) : Retry :=
  if source.keys.contains key then search (lookup key request) payload (source.finish.path key)
  else .unknown

end QuorumKit.Sharding
