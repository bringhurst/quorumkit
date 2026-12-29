/-!
# Can Alice's lost write explain Bob's answer?

Try Alice before Bob. Drop Alice and try again. The checker stops at the
first bad step of each order. The caller chooses the orders to try.
See Herlihy and Wing, Linearizability, §2.
-/

namespace QuorumKit.HistoryChecks.AtomicRegister

inductive Operation (Value : Type) where
  | read (reply : Option (Nat × Value))
  | write (value : Value) (reply : Option Nat)
  deriving DecidableEq, Repr

structure Record (Value : Type) where
  session : Nat
  start : Nat
  op : Operation Value
  deriving DecidableEq, Repr

variable {Value : Type}

def Record.finish (record : Record Value) : Option Nat :=
  match record.op with
  | .read reply => reply.map Prod.fst
  | .write _ reply => reply

def Record.endedBefore (record : Record Value) (start : Nat) : Bool :=
  record.finish.any (· < start)

/-- Keep a pending call in the recording. A new call from that client
needs a new session. Omit a refusal only if it had no effect. -/
def wellFormed (calls : List (Record Value)) : Bool :=
  decide (calls.map Record.start).Nodup && calls.all fun first =>
    first.finish.all (first.start < ·) && calls.all fun second =>
      first.session != second.session || second.start ≤ first.start || first.endedBefore second.start

inductive Problem where
  | malformed
  | unknown | repeated | latePredecessor | pendingRead | wrongValue | missing
  deriving DecidableEq, Repr

structure Failure where
  step : Nat
  start : Nat
  reason : Problem
  deriving DecidableEq, Repr

/-- Report the zero-based step and the start position written there.
The step after the last call checks for missing replies. -/
def replay [DecidableEq Value] (calls : List (Record Value)) (order : List Nat)
    (value : Value) (step : Nat) (rest : List Nat) : Option Failure :=
  match rest with
  | [] => none
  | start :: tail =>
    match calls.find? (·.start == start) with
    | none => some ⟨step, start, .unknown⟩
    | some record =>
      if order.idxOf start ≠ step then some ⟨step, start, .repeated⟩
      else if calls.any (fun prior => prior.endedBefore start && step ≤ order.idxOf prior.start) then
        some ⟨step, start, .latePredecessor⟩
      else match record.op with
        | .read none => some ⟨step, start, .pendingRead⟩
        | .read (some (_, answer)) =>
          if answer = value then replay calls order value (step + 1) tail
          else some ⟨step, start, .wrongValue⟩
        | .write next _ => replay calls order next (step + 1) tail

def check [DecidableEq Value] (initial : Value) (calls : List (Record Value)) (order : List Nat) :
    Option Failure :=
  if wellFormed calls then
    replay calls order initial 0 order <|>
      (calls.find? (fun completed => completed.finish.isSome && !order.contains completed.start)).map
        fun completed => ⟨order.length, completed.start, .missing⟩
  else some ⟨0, 0, .malformed⟩

end QuorumKit.HistoryChecks.AtomicRegister
