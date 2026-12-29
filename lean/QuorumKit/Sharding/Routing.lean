import QuorumKit.Sharding.Map

/-!
# Does term 90 beat term 1?

Group 7 retires at term 90. Group 9 starts at term 1 with a new
ownership generation. Bob gets a late advertisement for 7. Compare
terms only inside a group and generation. Check the command again
at the receiver, where a stale cache has no say in the decision.

See Glendenning et al., Scalable Consistency in Scatter, §4 on changes
between groups. Each gate tracks one range served by a replica group.
The host checks sender IDs and orders the saves in that group's log.
-/

namespace QuorumKit.Sharding

structure Route where
  group : Nat
  generation : Nat
  term : Nat
  deriving DecidableEq, Repr

structure CallId where
  sender : Nat
  boot : Nat
  sequence : Nat
  deriving DecidableEq, Repr

structure Request (size : Nat) where
  id : CallId
  key : Fin size
  route : Route
  deriving DecidableEq, Repr

variable {size : Nat}

def Row.route (row : Row size) (term : Nat) : Route := ⟨row.group, row.generation, term⟩

/-- Cache a route per key. A conflict in one generation needs a read
from the owning service. A gap sends the caller back there too. -/
def refresh (old : Option Route) (news : Route) : Option Route :=
  match old with
  | none => some news
  | some cached =>
    if cached.generation < news.generation then some news
    else if news.generation < cached.generation then some cached
    else if cached.group != news.group then none
    else if cached.term < news.term then some news else some cached

def Cache.request (cache : Cache size) (key : Fin size) (term : Nat → Nat) (id : CallId) :
    Option (Request size) := do
  let row ← cache.lookup key
  return ⟨id, key, row.route (term row.group)⟩

inductive Result where
  | accepted
  | duplicate
  | retry
  deriving DecidableEq, Repr

structure Gate (size : Nat) where
  row : Row size
  term : Nat
  retired : Bool := false
  seen : List CallId := []
  deriving DecidableEq, Repr

def Gate.route (gate : Gate size) := gate.row.route gate.term

/-- Check the whole batch in one committed state. A retry can regroup
items by the new map. Reuse an ID only for the same request. -/
def Gate.allows (gate : Gate size) (request : Request size) : Bool :=
  !gate.retired && request.route == gate.route && gate.row.arc.contains request.key

def Gate.apply (gate : Gate size) (call : Request size) (inventory : List (Request size) := []) :
    Gate size × Result :=
  if gate.allows call && inventory.all gate.allows then
    if call.id ∈ gate.seen then (gate, .duplicate)
    else ({ gate with seen := call.id :: gate.seen }, .accepted)
  else (gate, .retry)

/-- A group can serve two ranges at the same generation and term.
A stop names the full assignment so it reaches only one of them. -/
def Gate.stop (gate : Gate size) (expected : Row size) (term : Nat) : Gate size :=
  if expected = gate.row ∧ term = gate.term then { gate with retired := true } else gate

/-- Read the parent's committed stop and the current map before opening
one child. The host installs each range assignment once. -/
def Gate.child (gate : Gate size) (current : RangeMap size) (next : Row size) (term : Nat) :
    Option (Gate size) :=
  if gate.retired ∧ next ∈ current.rows ∧ next.arc.within gate.row.arc ∧
      gate.row.generation < next.generation then
    some { row := next, term }
  else none

/-- Check a negative reply against a fresh view at a read barrier.
A delayed reply to another call or key gives no answer. -/
def confirmsAbsence (current : RangeMap size) (term : Nat → Nat) (call reply : Request size) : Bool :=
  call == reply && current.request call.key term call.id == some call

end QuorumKit.Sharding
