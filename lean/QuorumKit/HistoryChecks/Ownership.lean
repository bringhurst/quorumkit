/-!
# Can a quiet handoff leave two writers open?

Replay the durable decisions for each affected key in service request.
A stop names the operation and both generations. Only the matching map
commit can open the way for the successor. Record a lost observation
as a gap at the source. A late reply to a caller changes no grant.
-/

namespace QuorumKit.HistoryChecks.Ownership

structure Writer where
  group : Nat
  generation : Nat
  term : Nat
  deriving Repr, DecidableEq

structure Transfer where
  operation : Nat
  key : Nat
  parent : Writer
  successor : Writer
  deriving Repr, DecidableEq

inductive Event where
  | retire (move : Transfer)
  | commit (move : Transfer)
  | activate (move : Transfer)
  | accept (key : Nat) (writer : Writer)
  | gap
  deriving Repr, DecidableEq

inductive Problem where
  | overlap | stale | wrongMove | missing
  deriving Repr, DecidableEq

structure Failure where
  index : Nat
  problem : Problem
  deriving Repr, DecidableEq

abbrev Grant := Nat × Writer

structure State where
  grants : List Grant
  stopped : List Transfer := []
  committed : List Transfer := []
  used : List (Nat × Nat) := []

/-- A single operation can affect many keys. Each key changes once. -/
def State.linked (state : State) : Event → Bool
  | .retire move => decide ((move.key, move.parent) ∈ state.grants ∧
      move.parent.generation < move.successor.generation ∧ (move.operation, move.key) ∉ state.used)
  | .commit move => decide (move ∈ state.stopped)
  | .activate move => decide (move ∈ state.committed)
  | .accept .. => true
  | .gap => false

def State.apply (state : State) : Event → State
  | .retire move =>
    { state with
      grants := state.grants.filter (·.1 != move.key)
      stopped := move :: state.stopped
      used := (move.operation, move.key) :: state.used }
  | .commit move =>
    { state with stopped := state.stopped.erase move, committed := move :: state.committed }
  | .activate move =>
    { state with
      grants := (move.key, move.successor) :: state.grants
      committed := state.committed.erase move }
  | _ => state

def State.exclusive (state : State) : Bool :=
  state.grants.all fun first => state.grants.all fun second =>
    first.1 != second.1 || first.2 == second.2

def State.authorized (state : State) : Event → Bool
  | .accept key writer => decide ((key, writer) ∈ state.grants)
  | _ => true

/-- Index zero checks the starting grants. Check again after every
change, including the last one when no later call reaches the service. -/
def replay (state : State) (index : Nat) (events : List Event) : Option Failure :=
  if state.exclusive then
    match events with
    | [] => none
    | event :: tail =>
      if event = .gap then some ⟨index, .missing⟩
      else if !state.linked event then some ⟨index, .wrongMove⟩
      else if !state.authorized event then some ⟨index, .stale⟩
      else replay (state.apply event) (index + 1) tail
  else some ⟨index, .overlap⟩

def check (grants : List Grant) (events : List Event) := replay { grants } 0 events

end QuorumKit.HistoryChecks.Ownership
