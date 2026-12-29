import QuorumKit.Paxos.Checkpoint
import QuorumKit.Paxos.Proposer

/-!
# Can C use the empty slot in B's reply?

B reports a checkpoint through slot 7. C has reached slot 5. Try to
propose Bob in slot 8. First C needs a copy of the book through slot 7.
Then it can use the usual highest vote rule above the cut. See *Paxos
Made Moderately Complex*, §4.2 and *Paxos Made Simple*, §2.2.
-/

namespace QuorumKit.Paxos

/-- A frozen promise names one checkpoint in this group and application
format. The peer can serve the state separately. -/
structure Offer (α : Type) where
  peer : Peer
  ballot : Ballot
  cut : Slot
  suffix : Acceptor α

variable {α σ : Type}

def Compact.offer (disk : Compact α σ) (peer : Peer) (b : Ballot) : Offer α :=
  ⟨peer, b, disk.checkpoint.cut, disk.suffix⟩

/-- A full log has cut zero. The host can send just the cuts to Lean. -/
def greatestCut (cuts : List Slot) : Slot :=
  cuts.max?.getD 0

namespace Offer

def greatest (rows : List (Offer α)) : Slot :=
  greatestCut (rows.map Offer.cut)

def project (rows : List (Offer α)) (s : Slot) : List (Promise α) :=
  rows.map fun row => ⟨row.peer, row.ballot, row.suffix.accepted s⟩

end Offer

/-- Freeze one quorum for the ballot. Check the local promise again
when the transfer finishes. A higher promise ends this takeover. -/
def Compact.select (disk : Compact α σ) (group : Configuration) (b : Ballot)
    (rows : List (Offer α)) (s : Slot) (fresh : α) : Option (Vote α) :=
  if disk.suffix.promised = b ∧ Offer.greatest rows ≤ disk.checkpoint.cut ∧ disk.checkpoint.cut < s then
    propose group b (Offer.project rows s) fresh
  else none

end QuorumKit.Paxos
