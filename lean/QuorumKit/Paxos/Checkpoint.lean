import QuorumKit.Paxos.Acceptor

/-!
# Can C reuse slot 1 for another fee?

A and B recorded Alice's fee in slot 1. Both saved the book and erased the vote.
C wakes up with a higher ballot and asks B to vote for Bob in slot 1.
Try the slot check before looking up B's last vote.

See van Renesse and Altınbüken, *Paxos Made Moderately Complex*, §4.2.
Our cut names the last closed slot. The first open slot is cut + 1.
-/

namespace QuorumKit.Paxos

/-- Work in one fixed group with one application format. The state
includes the answers to repeated requests. Only this part can travel. -/
structure Checkpoint (σ : Type) where
  cut : Slot
  state : σ
  deriving DecidableEq, Repr

/-- A peer publishes both parts together. Its own promise covers the log. -/
structure Compact (α σ : Type) where
  checkpoint : Checkpoint σ
  suffix : Acceptor α

variable {α σ : Type}

def Acceptor.afterCut (disk : Acceptor α) (cut : Slot) : Acceptor α :=
  { disk with accepted := fun s => if cut < s then disk.accepted s else none }

namespace Compact

/-- Use the local disk at publication time. It may have promised a
higher ballot or saved another vote while the checkpoint was in flight. -/
def install (disk : Compact α σ) (incoming : Checkpoint σ) : Compact α σ :=
  if disk.checkpoint.cut < incoming.cut then
    ⟨incoming, disk.suffix.afterCut incoming.cut⟩
  else disk

/-- On success, send the checkpoint and suffix from this promise. -/
def prepare (disk : Compact α σ) (b : Ballot) : Option (Compact α σ) :=
  (disk.suffix.prepare b).map fun suffix => { disk with suffix }

def accept [DecidableEq α] (disk : Compact α σ) (s : Slot) (v : Vote α) : Option (Compact α σ) :=
  if disk.checkpoint.cut < s then
    (disk.suffix.accept s v).map fun suffix => { disk with suffix }
  else none

end Compact
end QuorumKit.Paxos
