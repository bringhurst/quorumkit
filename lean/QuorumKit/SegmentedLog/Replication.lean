/-!
# Which replicas can lead after a lost reply?

One metadata group orders changes of leader and in-sync set for one log.
Each change fences the old epoch. A follower fetches a suffix into memory.
It can acknowledge that suffix only after a sync. The two policies differ
in which disks must reply before the high watermark can move.
-/

namespace QuorumKit.SegmentedLog.Replication

inductive Policy where
  | all
  | inSync (minimum : Nat)
  deriving Repr, DecidableEq

structure Metadata where
  epoch : Nat
  leader : Nat
  assigned : List Nat
  eligible : List Nat
  deriving Repr, DecidableEq

/-- Check the policy on admission and again when collecting the replies.
A smaller set can still elect a leader and serve committed reads. -/
def Metadata.ready (m : Metadata) (policy : Policy) : Bool :=
  decide (m.leader ∈ m.eligible ∧ m.eligible.Nodup) &&
    match policy with
    | .all => m.assigned.all (· ∈ m.eligible)
    | .inSync minimum => decide (0 < minimum ∧ minimum ≤ m.eligible.length)

/-- A new leader must already belong to the old in-sync set. A replica
joining that set must first sync through the current high watermark. -/
def Metadata.change (m : Metadata) (expected leader : Nat) (members : List Nat)
    (caughtUp : Nat → Bool) : Option Metadata :=
  if expected = m.epoch ∧ leader ∈ m.eligible ∧ leader ∈ members ∧ members.Nodup ∧
      members.all (fun id => decide (id ∈ m.assigned) && (decide (id ∈ m.eligible) || caughtUp id)) then
    some { m with epoch := m.epoch + 1, leader, eligible := members }
  else none

structure Replica (α : Type) where
  saved : List α := []
  pending : List α := []
  online : Bool := true
  deriving Repr, DecidableEq

variable {α : Type}

/-- The log end counts records on disk and in memory. The next append
gets this offset. A crash can move it back to `saved.length`. -/
def Replica.log (r : Replica α) := r.saved ++ r.pending

structure State (α : Type) where
  metadata : Metadata
  copies : Nat → Replica α := fun _ => {}
  high : Nat := 0

namespace State

/-- Reject repeated IDs before the first election. Shrinking the
in-sync set later must never hide a duplicate in the assignment. -/
def start (leader : Nat) (followers : List Nat) : Option (State α) := do
  let members := leader :: followers
  guard members.Nodup
  return { metadata := ⟨0, leader, members, members⟩ }

def primary (s : State α) := s.copies s.metadata.leader

/-- `high` is the first offset outside the committed prefix of this log.
Read the bytes from the leader's disk. Metadata holds no spare copy. -/
def committed (s : State α) := s.primary.saved.take s.high

def read (s : State α) : Option (List α) :=
  if s.primary.online then some s.committed else none

def put (s : State α) (id : Nat) (r : Replica α) : State α :=
  { s with copies := fun peer => if peer = id then r else s.copies peer }

end State

inductive Action (α : Type) where
  | append (record : α)
  | fetch (id : Nat)
  | sync (id : Nat)
  | crash (id : Nat)
  | restart (id : Nat)
  | truncate (id count : Nat)
  | configure (leader : Nat) (members : List Nat)
  | advance (count : Nat)
  deriving Repr, DecidableEq

/-- A lagging follower can still fetch and sync. An unassigned ID
has no disk in this group. `configure` checks its whole roster below. -/
def Action.addressed (members : List Nat) : Action α → Bool
  | .fetch id | .sync id | .truncate id _ | .crash id | .restart id => decide (id ∈ members)
  | .configure .. | .append .. | .advance .. => true

namespace State

variable [DecidableEq α]

/-- Model an authenticated cumulative acknowledgment by inspecting the
sender's durable bytes at the time of its reply. An offline replica can
hold a good copy without answering the current request. -/
def confirms (s : State α) (records : List α) (id : Nat) : Bool :=
  (s.copies id).online && decide (records <+: (s.copies id).saved)

/-- A metadata commit installs one decision. The caller orders these
commits and rejects work from fenced leaders before it reaches a disk. -/
def configure (s : State α) (epoch leader : Nat) (members : List Nat) : Option (State α) := do
  let candidate := s.copies leader
  guard candidate.online

  let proposed := candidate.saved.take s.high
  let metadata ← s.metadata.change epoch leader members (s.confirms proposed)
  return { s with metadata }

/-- A follower with a divergent disk must truncate before fetching again.
Discard any outstanding fetch when installing the new suffix. -/
def fetch (s : State α) (id : Nat) : Option (State α) :=
  let r := s.copies id
  if id ≠ s.metadata.leader ∧ s.primary.online ∧ r.online ∧ r.saved <+: s.primary.log then
    some (s.put id { r with pending := s.primary.log.drop r.saved.length })
  else none

def advance (s : State α) (policy : Policy) (count : Nat) : Option (State α) :=
  if s.metadata.ready policy ∧ s.high < count ∧ count ≤ s.primary.saved.length ∧
      s.metadata.eligible.all (s.confirms (s.primary.saved.take count)) then
    some { s with high := count }
  else none

/-- A request names the metadata epoch it observed. Local disk events run
in the epoch in which they occur. A delayed request can fail at this gate. -/
def step (s : State α) (policy : Policy) (epoch : Nat) (action : Action α) : Option (State α) :=
  if epoch ≠ s.metadata.epoch ∨ !action.addressed s.metadata.assigned then none else
    match action with
    | .append record =>
      if s.metadata.ready policy ∧ s.primary.online then
        some (s.put s.metadata.leader { s.primary with pending := s.primary.pending ++ [record] })
      else none
    | .fetch id => s.fetch id
    | .sync id =>
      let r := s.copies id
      if r.online then some (s.put id { r with saved := r.log, pending := [] }) else none
    | .crash id => some (s.put id { s.copies id with pending := [], online := false })
    | .restart id => some (s.put id { s.copies id with online := true })
    | .truncate id count =>
      let r := s.copies id
      if id ≠ s.metadata.leader ∧ r.online ∧ count ≤ r.saved.length ∧
          (id ∉ s.metadata.eligible ∨ s.high ≤ count) then
        some (s.put id { r with saved := r.saved.take count, pending := [] })
      else none
    | .configure leader members => s.configure epoch leader members
    | .advance count => s.advance policy count

/-- One schedule for bringing an assigned replica back into the in-sync
set. `cut` counts records to keep on that disk. Use the same epoch at
every step, including the metadata change. Each disk step can complete
before the next request fails or gets lost. -/
def rejoin (s : State α) (policy : Policy) (epoch id cut : Nat) : Option (State α) := do
  guard (id ∉ s.metadata.eligible)
  let trimmed ← s.step policy epoch (.truncate id cut)
  let copied ← trimmed.step policy epoch (.fetch id)
  let synced ← copied.step policy epoch (.sync id)
  synced.step policy epoch (.configure s.metadata.leader (id :: s.metadata.eligible))

end State
end QuorumKit.SegmentedLog.Replication
