import QuorumKit.Paxos.Ballot

/-!
# What must survive a power cut?

A promises ballot 8, replies and loses power. A late accept for ballot 7
arrives on restart. Predict the answer if A forgot the promise. The host
must save the new disk image before sending any positive reply.

One drawing uses one slot. Multi-Paxos shares a promise across slots and
keeps a separate vote for each. See Lamport, [Paxos Made Simple](https://lamport.azurewebsites.net/pubs/paxos-simple.pdf),
§§2.2 and 3. Ballot zero means no promise yet.
-/

namespace QuorumKit.Paxos

structure Acceptor (α : Type) where
  promised : Ballot := 0
  accepted : Slot → Option (Vote α) := fun _ => none

variable {α : Type}

/-- An accept can reach a peer outside the prepare quorum. A duplicate
must name the same value the peer already saved in this slot. -/
def canAccept (promised previous ballot : Ballot) (sameValue : Bool) : Bool :=
  ballot != 0 && promised ≤ ballot && (previous != ballot || sameValue)

def Acceptor.prepare (disk : Acceptor α) (ballot : Ballot) : Option (Acceptor α) :=
  if disk.promised < ballot then some { disk with promised := ballot } else none

def Acceptor.accept [DecidableEq α] (disk : Acceptor α) (slot : Slot) (vote : Vote α) :
    Option (Acceptor α) :=
  let old := disk.accepted slot
  let previous := (old.map Vote.ballot).getD 0
  if canAccept disk.promised previous vote.ballot (decide (old = some vote)) then
    some { promised := vote.ballot,
           accepted := fun i => if i = slot then some vote else disk.accepted i }
  else none

end QuorumKit.Paxos
