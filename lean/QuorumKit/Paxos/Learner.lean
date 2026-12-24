import QuorumKit.Paxos.Ballot
import QuorumKit.Paxos.Quorum

/-!
# Do two replies mean Steve won?

A accepted Steve at ballot 5. B accepted Steve at ballot 7. A learner
needs a quorum for one proposal. Count replies from the same slot with
both the ballot and value in hand. See *Paxos Made Simple*, §2.3.
-/

namespace QuorumKit.Paxos

variable {α : Type} [DecidableEq α]

def supporters (proposal : Vote α) (replies : List (Peer × Vote α)) : List Peer :=
  replies.filterMap fun (peer, vote) => if vote = proposal then some peer else none

def learned (c : Configuration) (proposal : Vote α) (replies : List (Peer × Vote α)) : Bool :=
  c.valid && proposal.ballot != 0 && c.acceptCount ≤ c.count (supporters proposal replies)

end QuorumKit.Paxos
