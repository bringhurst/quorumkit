import QuorumKit.ABD.Client

/-!
# Can B reserve eight and recover A's eight?

A and B both saw seven. B saved (8, B) before sending its order.
A's (8, A) ranks below that pair. Reject a disk that claims B reserved
eight and still holds A's eight. See Lynch and Shvartsman, §4.1.
-/

namespace QuorumKit.ABD

/-- The host binds this peer to one group, writer policy and initial value. -/
structure Site where
  peer : Nat
  group : Group
  writers : Writers
  deriving DecidableEq, Repr

/-- A reader can forward another peer's tag. Only the writer named by
that tag can have made the reservation. Zero names the initial value. -/
def Site.allows (site : Site) (tag : Tag) : Bool :=
  if tag.counter = 0 then decide (tag = Tag.initial)
  else decide (tag.counter < 2^63) && site.group.peers.contains tag.writer &&
    match site.writers with
    | .single writer => tag.writer == writer
    | .multi => true

structure Disk (α : Type) where
  generation : Nat
  sequence : Nat
  reserved : Nat
  cell : Cell α
  deriving DecidableEq, Repr

inductive Failure where
  | busy
  | notWriter
  | exhausted
  | conflict
  | lostReservation
  deriving DecidableEq, Repr

namespace Disk

variable {α : Type}

def initial (value : α) : Disk α := ⟨1, 0, 0, .initial value⟩

/-- Every reservation reaches the local server before the write leaves.
A later copy can raise the tag without changing the reservation. -/
def floor (disk : Disk α) (peer : Nat) : Tag :=
  if disk.reserved = 0 then Tag.initial else ⟨disk.reserved, peer⟩

def remembers (disk : Disk α) (peer : Nat) (tag : Tag) : Bool :=
  decide (tag.writer = peer → tag.counter ≤ disk.reserved)

/-- Check the counters after the host has located the latest complete
image. An older image can pass every check here. -/
def valid (disk : Disk α) (site : Site) : Bool :=
  site.allows disk.cell.tag && disk.remembers site.peer disk.cell.tag &&
  decide (disk.sequence < disk.generation ∧ disk.generation < 2^63 ∧
    (disk.generation = 1 → disk.cell.tag = Tag.initial) ∧
    disk.floor site.peer ≤ disk.cell.tag) &&
  match site.writers with
  | .single writer => decide (disk.reserved ≤ disk.sequence ∧
      disk.reserved = if site.peer = writer then disk.cell.tag.counter else 0)
  | .multi => decide (disk.sequence = 0 → disk.reserved = 0)

/-- Both a remote copy and a local write use the same server rule. -/
def put [DecidableEq α] (disk : Disk α) (peer : Nat) (cell : Cell α) : Except Failure (Disk α) :=
  if !disk.remembers peer cell.tag then .error .lostReservation
  else match disk.cell.install cell with
    | some saved => .ok { disk with cell := saved }
    | none => .error .conflict

/-- The sequence, reservation and local copy share one save. Compare the
whole cell so a skipped save means the disk is unchanged. -/
def publish [DecidableEq α] (before after : Disk α) : Except Failure (Disk α) :=
  if after = before then .ok before
  else if before.generation + 1 < 2^63 then .ok { after with generation := before.generation + 1 }
  else .error .exhausted

end Disk
end QuorumKit.ABD
