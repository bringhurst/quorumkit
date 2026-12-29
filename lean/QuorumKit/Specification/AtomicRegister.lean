/-!
# Did the sign ever say Steve?

Alice starts a write and loses her connection. Bob reads Steve. A second
reader sees Gale after Bob gets home. Try putting Alice's write anywhere
in a sequential account of the day's calls.

We can finish a pending write to explain Bob's answer. We still have to
explain the next read in the same order. See Herlihy and Wing,
[Linearizability](https://doi.org/10.1145/78969.78972), §2.
-/

namespace QuorumKit.Specification.AtomicRegister

/-- Event positions come from one history. A pending read has no answer. -/
inductive Access (α : Type) where
  | read (reply : Option (Nat × α))
  | write (value : α) (reply : Option Nat)
  deriving DecidableEq, Repr

structure Call (α : Type) where
  client : Nat
  start : Nat
  access : Access α
  deriving DecidableEq, Repr

variable {α : Type}

def Call.finish (op : Call α) : Option Nat :=
  match op.access with
  | .read reply => reply.map Prod.fst
  | .write _ reply => reply

def Call.Writes (op : Call α) (value : α) : Prop :=
  ∃ reply, op.access = .write value reply

def Call.Precedes (first second : Call α) : Prop :=
  ∃ t, first.finish = some t ∧ t < second.start

/-- Each client runs one call at a time. A restarted client with an
unanswered request starts a new session. -/
structure WellFormed (calls : List (Call α)) : Prop where
  starts : (calls.map Call.start).Nodup
  intervals : ∀ op ∈ calls, ∀ t, op.finish = some t → op.start < t
  serial : ∀ a ∈ calls, ∀ b ∈ calls, a.client = b.client → a.start < b.start → a.Precedes b

/-- A start position identifies one call in the recording. -/
theorem WellFormed.eq_of_same_start {calls : List (Call α)} (formed : WellFormed calls)
    {first second : Call α} (firstSeen : first ∈ calls) (secondSeen : second ∈ calls)
    (same : first.start = second.start) : first = second := by
  obtain ⟨firstIndex, firstFits, rfl⟩ := List.mem_iff_getElem.mp firstSeen
  obtain ⟨secondIndex, secondFits, rfl⟩ := List.mem_iff_getElem.mp secondSeen

  have equal : (calls.map Call.start)[firstIndex]'(by simpa) =
      (calls.map Call.start)[secondIndex]'(by simpa) := by
    simpa using same

  have := formed.starts.getElem_inj.mp equal
  subst secondIndex
  rfl

/-- Read from the last preceding write, or from the initial sign when
there is no such write. Only writes kept in the account can explain a read. -/
def ReadsFrom (initial : α) (keep : Call α → Prop) (before : Call α → Call α → Prop)
    (reader : Call α) (value : α) : Prop :=
  (value = initial ∧ ∀ w, keep w → (∃ x, w.Writes x) → ¬ before w reader) ∨
  ∃ w, keep w ∧ w.Writes value ∧ before w reader ∧
    ∀ other, keep other → (∃ x, other.Writes x) → before other reader →
      other = w ∨ before other w

/-- The witness orders a subset of a finite history. Include every
completed call. A pending write can explain an answer too.
Real time also preserves program order for a well-formed client. -/
structure Account (initial : α) (calls : List (Call α)) where
  keep : Call α → Prop
  before : Call α → Call α → Prop
  included : ∀ op, keep op → op ∈ calls
  complete : ∀ op ∈ calls, op.finish.isSome → keep op
  pending : ∀ op, keep op → op.finish = none → ∃ x, op.Writes x
  strict : ∀ op, ¬ before op op
  transitive : ∀ {a b c}, before a b → before b c → before a c
  total : ∀ a, keep a → ∀ b, keep b → a ≠ b → before a b ∨ before b a
  realTime : ∀ a, keep a → ∀ b, keep b → a.Precedes b → before a b
  reads : ∀ op ∈ calls, ∀ t value, op.access = .read (some (t, value)) →
    ReadsFrom initial keep before op value

def Linearizable (initial : α) (calls : List (Call α)) : Prop :=
  WellFormed calls ∧ Nonempty (Account initial calls)

end QuorumKit.Specification.AtomicRegister
