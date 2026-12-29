import QuorumKit.ABD.Quorum
import QuorumKit.ABD.Server

/-!
# Can a read finish a write?

Only A has seen Alice's new sign. Bob asks A and B. If Bob goes home with
Steve right now, the next reader can ask B and C and see Gale. Freeze
Bob's answer and copy it to a quorum first. See Attiya, Bar-Noy and Dolev,
[Sharing Memory Robustly](https://groups.csail.mit.edu/tds/papers/Attiya/JACM95.pdf), §4.
-/

namespace QuorumKit.ABD

structure Request where
  owner : Nat
  sequence : Nat
  deriving DecidableEq, Repr

/-- Persist the sequence before a request leaves. A late reply after
restart belongs to the previous call. -/
def reserve (owner previous : Nat) : Request := ⟨owner, previous + 1⟩

structure Report (α : Type) where
  request : Request
  peer : Nat
  cell : Cell α
  deriving DecidableEq, Repr

structure Ack where
  request : Request
  peer : Nat
  requested : Tag
  saved : Tag
  deriving DecidableEq, Repr

variable {α : Type}

/-- Return the actual report so the caller can look up the value by peer. -/
def highest : List (Report α) → Option (Report α)
  | [] => none
  | first :: rest =>
    match highest rest with
    | none => some first
    | some best => if first.cell.tag < best.cell.tag then some best else some first

def select (group : Group) (id : Request) (answers : List (Report α)) : Option (Report α) :=
  if answers.all (·.request == id) && group.enough group.queries (answers.map (·.peer)) then
    highest answers
  else none

def Ack.confirms (id : Request) (tag : Tag) (a : Ack) : Bool :=
  decide (a.request = id ∧ a.requested = tag ∧ tag ≤ a.saved)

def acknowledged (group : Group) (id : Request) (tag : Tag) (answers : List Ack) : Bool :=
  group.enough group.propagations (answers.map (·.peer)) && answers.all (Ack.confirms id tag)

inductive Writers where
  | single (peer : Nat)
  | multi
  deriving DecidableEq, Repr

/-- A single writer can skip the query. Only that writer may start here. -/
def singleWrite (writer reserved : Nat) (id : Request) (value : α) : Option (Cell α) :=
  if id.owner = writer then some ⟨Tag.next Tag.initial reserved writer, value⟩ else none

/-- Two writers can both see seven. Give each its own eight and save the
reservation before copying. See Lynch and Shvartsman, §4.1. -/
def multiWrite (group : Group) (id : Request) (reserved : Nat) (value : α)
    (answers : List (Report α)) : Option (Cell α) :=
  if group.peers.contains id.owner then
    (select group id answers).map fun best => ⟨Tag.next best.cell.tag reserved id.owner, value⟩
  else none

inductive Client (α : Type) where
  | querying (id : Request)
  | copying (id : Request) (candidate : Cell α)
  | finished (result : Cell α)
  deriving DecidableEq, Repr

namespace Client

/-- A second batch of query replies cannot replace the chosen pair. -/
def queried (group : Group) (answers : List (Report α)) : Client α → Client α
  | .querying id =>
    match select group id answers with
    | some best => .copying id best.cell
    | none => .querying id
  | state => state

def propagated (group : Group) (answers : List Ack) : Client α → Client α
  | .copying id candidate =>
    if acknowledged group id candidate.tag answers then .finished candidate
    else .copying id candidate
  | state => state

theorem frozen (group : Group) (answers : List (Report α)) (id : Request) (candidate : Cell α) :
    queried group answers (.copying id candidate) = .copying id candidate := rfl

theorem finished_once (group : Group) (answers : List Ack) (candidate : Cell α) :
    propagated group answers (.finished candidate) = .finished candidate := rfl

end Client
end QuorumKit.ABD
