import QuorumKit.ABD.Storage

/-!
# Which name goes home with Bob?

C reports Steve. Bob starts copying Steve. Alice sends Shirley to Bob's
server before the last acknowledgment comes back. The server should
keep Shirley. Bob should still go home with Steve. Follow the two pairs
in `Replica.disk` and `Pending.copy`. See Attiya, Bar-Noy and Dolev, §4.
-/

namespace QuorumKit.ABD

inductive Message (α : Type) where
  | query (id : Request)
  | report (id : Request) (cell : Cell α)
  | copy (id : Request) (cell : Cell α)
  | ack (id : Request) (requested saved : Tag)
  deriving DecidableEq, Repr

/-- The host checks the group and authenticates the sender. On a reply,
this peer owns the request. On a copy the sender can be a reader. -/
def Message.valid {α : Type} (site : Site) (sender : Nat) (message : Message α) : Bool :=
  let owns (peer : Nat) (id : Request) := decide (peer = id.owner ∧ 0 < id.sequence ∧ id.sequence < 2^63)
  sender != site.peer && site.group.peers.contains sender &&
    match message with
    | .query id => owns sender id
    | .report id cell => owns site.peer id && site.allows cell.tag
    | .copy id cell => owns sender id && site.allows cell.tag
    | .ack id requested saved => owns site.peer id && site.allows requested && site.allows saved

inductive Pending (α : Type) where
  | idle
  | query (write : Option α) (answers : List (Report α))
  | copy (writing : Bool) (candidate : Cell α) (acks : List Ack)
  deriving DecidableEq, Repr

structure Replica (α : Type) where
  site : Site
  disk : Disk α
  pending : Pending α := .idle
  deriving DecidableEq, Repr

inductive Completion (α : Type) where
  | read (id : Request) (cell : Cell α)
  | written (id : Request) (tag : Tag)
  deriving DecidableEq, Repr

/-- Every packet from one event carries the same message. Encode it once. -/
structure Send (α : Type) where
  peers : List Nat
  message : Message α
  deriving DecidableEq, Repr

structure Step (α : Type) where
  next : Replica α
  started : Option Request := none
  send : Option (Send α) := none
  completed : Option (Completion α) := none
  deriving DecidableEq, Repr

namespace Replica

variable {α : Type}

def id (r : Replica α) : Request := ⟨r.site.peer, r.disk.sequence⟩

/-- Reopen discards the caller. A delayed reply has the old request number. -/
def reopen (site : Site) (disk : Disk α) : Option (Replica α) :=
  if disk.valid site then some { site, disk } else none

def retry (r : Replica α) : Step α :=
  let missing (peers : List Nat) := r.site.group.peers.filter fun p => !peers.contains p
  match r.pending with
  | .idle => { next := r }
  | .query _ answers =>
    { next := r, send := some ⟨missing (answers.map (·.peer)), .query r.id⟩ }
  | .copy _ cell acks =>
    { next := r, send := some ⟨missing (acks.map (·.peer)), .copy r.id cell⟩ }

/-- Count the local server in exactly the same way as its neighbors.
The last answer can name a later pair. Return the frozen one. -/
def count (r : Replica α) (writing : Bool) (cell : Cell α) (acks : List Ack) : Step α :=
  if acknowledged r.site.group r.id cell.tag acks then
    let result := if writing then Completion.written r.id cell.tag else .read r.id cell
    { next := { r with pending := .idle }, completed := some result }
  else
    { next := { r with pending := .copy writing cell acks } }

variable [DecidableEq α]

/-- Start propagation after reserving the tag for a new write. A read
copies its answer without taking a writer number. -/
def copy (r : Replica α) (writing : Bool) (candidate : Cell α) : Except Failure (Step α) := do
  if candidate.tag.counter ≥ 2^63 then throw .exhausted
  let reserved := if writing then candidate.tag.counter else r.disk.reserved
  let disk ← ({ r.disk with reserved } : Disk α).put r.site.peer candidate

  let ack := Ack.mk r.id r.site.peer candidate.tag disk.cell.tag
  let step := ({ r with disk } : Replica α).count writing candidate [ack]
  return { step with send := step.next.retry.send }

/-- A multi-writer query orders the new tag above every report and
above any attempt the caller lost on restart. See Lynch and Shvartsman, §4.1. -/
def collect (r : Replica α) (write : Option α) (answers : List (Report α)) : Except Failure (Step α) :=
  let candidate := match write with
    | none => (select r.site.group r.id answers).map (·.cell)
    | some value => multiWrite r.site.group r.id r.disk.reserved value answers

  match candidate with
  | some cell => r.copy write.isSome cell
  | none => .ok { next := { r with pending := .query write answers } }

/-- The host must save the new generation before releasing any effect.
On failure it must discard the step and reopen the surviving image. -/
def stage (r : Replica α) (step : Step α) : Except Failure (Step α) := do
  let disk ← r.disk.publish step.next.disk
  if !disk.valid r.site then throw .lostReservation

  return { step with next := { site := r.site, disk, pending := step.next.pending } }

/-- A sole writer already knows the highest counter. Every other call
starts with a query that includes this server's own answer. -/
def firstTrip (r : Replica α) (write : Option α) : Except Failure (Step α) :=
  match write, r.site.writers with
  | some value, .single writer =>
    match singleWrite writer r.disk.reserved r.id value with
    | some cell => r.copy true cell
    | none => .error .notWriter
  | _, _ => do
    if write.isSome && r.disk.cell.tag.counter + 1 ≥ 2^63 then throw .exhausted

    let first := Report.mk r.id r.site.peer r.disk.cell
    let step ← r.collect write [first]
    return { step with send := step.next.retry.send }

def beginCall (r : Replica α) (write : Option α) : Except Failure (Step α) := do
  if r.pending ≠ .idle then throw .busy

  let id := reserve r.site.peer r.disk.sequence
  let next := { r with disk.sequence := id.sequence }
  let step ← next.firstTrip write
  r.stage { step with started := some id }

/-- Admit one reply per peer for the current request and phase. A server
may answer other callers throughout both trips. -/
def receive (r : Replica α) (sender : Nat) (message : Message α) : Except Failure (Step α) := do
  let silent : Step α := { next := r }
  if !message.valid r.site sender then return silent

  match message, r.pending with
  | .query id, _ =>
    return { next := r, send := some ⟨[sender], .report id r.disk.cell⟩ }
  | .copy id cell, _ =>
    let disk ← r.disk.put r.site.peer cell
    r.stage { next := { r with disk }, send := some ⟨[sender], .ack id cell.tag disk.cell.tag⟩ }
  | .report id cell, .query write answers =>
    if id ≠ r.id then return silent
    if !r.disk.remembers r.site.peer cell.tag then throw .lostReservation
    if answers.any (fun a => decide (a.cell.tag = cell.tag ∧ a.cell.value ≠ cell.value)) then
      throw .conflict
    if answers.any (·.peer == sender) then return silent

    let step ← r.collect write (⟨id, sender, cell⟩ :: answers)
    r.stage step
  | .ack id requested saved, .copy writing candidate acks =>
    if id ≠ r.id ∨ requested ≠ candidate.tag then return silent
    if !r.disk.remembers r.site.peer saved then throw .lostReservation
    if acks.any (·.peer == sender) then return silent

    let ack := Ack.mk id sender requested saved
    if !ack.confirms r.id candidate.tag then return silent
    return r.count writing candidate (ack :: acks)
  | _, _ => return silent

end Replica
end QuorumKit.ABD
