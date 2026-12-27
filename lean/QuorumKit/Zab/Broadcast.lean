import QuorumKit.Foundation.Majority

/-!
# Can the printer put a name on page 7 yet?

A sends two changes: insert page 7, then print Steve on it. B can save
both before A confirms the first. Give A two copies of B's reply and
try to commit the second change first.

Start after synchronization with one primary and a fixed voter list.
Each peer has already delivered the initial history. The lists below
start with the first new transaction in this epoch. A crash ends that
peer's participation. Recovery needs another synchronization.

See Junqueira, Reed and Serafini, [Zab](https://www.cs.cornell.edu/courses/cs6452/2012sp/papers/zab-ieee.pdf),
§§II–IV, phase 3. Use a separate ordered channel per peer and epoch.
The host authenticates the sender and saves each append before sending
its ACK. No step reads a clock.
-/

namespace QuorumKit.Zab

abbrev Peer := Nat

structure Epoch where
  number : Nat
  primary : Peer
  voters : List Peer
  deriving DecidableEq, Repr

structure Zxid where
  epoch : Nat
  counter : Nat
  deriving DecidableEq, Repr

structure Transaction (α : Type) where
  id : Zxid
  value : α
  deriving DecidableEq, Repr

/-- The channel identifies the voter. The ACK carries the transaction ID. -/
structure Ack where
  sender : Peer
  id : Zxid
  deriving DecidableEq, Repr

/-- Keep the voter list and primary fixed for the life of each log. -/
structure Leader (e : Epoch) (α : Type) where
  issued : List α := []
  committed : Nat := 0
  deriving DecidableEq, Repr

/-- The leader also runs a follower. Its vote needs the same save. -/
structure Follower (e : Epoch) (α : Type) where
  saved : List α := []
  delivered : Nat := 0
  deriving DecidableEq, Repr

variable {e : Epoch} {α : Type}

/-- ZooKeeper packs the epoch into the high half of a signed long.
Reserve counter zero for NEWLEADER and all ones for rollover. See
ZooKeeper 3.10.0, `ZxidUtils` and `Leader.propose` (ZOOKEEPER-1277). -/
def Zxid.valid (id : Zxid) : Bool :=
  decide (0 < id.epoch ∧ id.epoch < 2^31 ∧ 0 < id.counter ∧ id.counter < 0xffffffff)

def Epoch.valid (e : Epoch) : Bool :=
  decide (e.voters.Nodup ∧ e.primary ∈ e.voters) && (Zxid.mk e.number 1).valid

/-- Step l.3.1. Number proposals in broadcast order. Several can be in flight. -/
def Leader.propose (leader : Leader e α) (value : α) : Option (Leader e α × Transaction α) :=
  let id : Zxid := ⟨e.number, leader.issued.length + 1⟩

  if e.valid && id.valid then
    some ({ leader with issued := leader.issued ++ [value] }, ⟨id, value⟩)
  else none

/-- Step f.3.2. Save the new log before sending the ACK. -/
def Follower.accept (f : Follower e α) (localId sender : Peer)
    (tx : Transaction α) : Option (Follower e α × Ack) :=
  if e.valid ∧ localId ∈ e.voters ∧ sender = e.primary ∧ tx.id.valid ∧
      tx.id = ⟨e.number, f.saved.length + 1⟩ then
    some ({ f with saved := f.saved ++ [tx.value] }, ⟨localId, tx.id⟩)
  else none

/-- Step l.3.2. Count each voter once for the next outstanding zxid.
Keep later replies for the next call. See also ZooKeeper `Leader.tryToCommit`. -/
def Leader.commit (leader : Leader e α) (replies : List Ack) : Option (Leader e α × Zxid) :=
  let id : Zxid := ⟨e.number, leader.committed + 1⟩

  if e.valid ∧ id.valid ∧ leader.committed < leader.issued.length ∧
      Foundation.hasMajority e.voters (fun p => replies.contains ⟨p, id⟩) then
    some ({ leader with committed := id.counter }, id)
  else none

/-- Step f.3.3. A COMMIT names the next saved transaction to deliver. -/
def Follower.deliver (f : Follower e α) (sender : Peer) (id : Zxid) : Option (Follower e α × α) :=
  if e.valid ∧ sender = e.primary ∧ id.valid ∧ id = ⟨e.number, f.delivered + 1⟩ then
    f.saved[f.delivered]?.map fun value => ({ f with delivered := id.counter }, value)
  else none

end QuorumKit.Zab
