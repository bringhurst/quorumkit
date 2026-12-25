import QuorumKit.Paxos.Ballot
import QuorumKit.Paxos.Quorum

/-!
# Did the two missing voters settle the drawing?

A voted for Steve. B voted for Shirley. C promised without voting.
D and E have yet to answer. If three votes could win a fast round,
either customer might already own the name. Try four votes. What
changes if C reports Steve too?

See Lamport, *Fast Paxos*, §3.1, Observation 4, and Howard, Charapko
and Mortier, *Fast Flexible Paxos*, equations 11–14.
-/

namespace QuorumKit.Paxos.Fast

/-- Keep the same prepare rule in every round of this drawing. Only
one coordinator can propose in a classic round. In a fast round it
can let customers send competing names straight to the voters. -/
structure Quorums where
  classic : Configuration
  fastCount : Nat

namespace Quorums

def valid (q : Quorums) : Bool :=
  let size := q.classic.peers.length
  q.classic.valid && decide (q.fastCount ≤ size ∧ 2 * size < q.classic.prepareCount + 2 * q.fastCount)

variable {α : Type} [DecidableEq α]

/-- A missing voter could have backed either customer. An answer of
`none` rules out a vote. Check the whole vote, including its round.
Use this test at the highest round in the prepare replies. -/
def possible (q : Quorums) (answered : List Peer) (report : Peer → Option (Vote α))
    (vote : Vote α) : Bool :=
  decide (q.fastCount ≤ q.classic.peers.countP fun peer =>
    !answered.contains peer || report peer == some vote)

end Quorums
end QuorumKit.Paxos.Fast
