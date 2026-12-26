import QuorumKit.Paxos.Acceptor
import QuorumKit.Paxos.Learner
import QuorumKit.Paxos.Proposer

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

inductive Kind where
  | fast
  | classic
  deriving DecidableEq, Repr

/-- Give each coordinator a pair of consecutive rounds. Save the round
number with every vote. A restart can read the kind from that number.
Round zero still means no promise. -/
def kind (round : Ballot) : Kind :=
  if round % 2 == 1 then .fast else .classic

/-- Give A the first two columns. A collision in round 1 can go
straight to round 2. After B promises 3, A must skip both columns. -/
def nextRound (size peer : Nat) (floor : Ballot) (requested : Kind) : Ballot :=
  let column := 2 * peer + (if requested = .fast then 0 else 1)
  Ballot.next (2 * size) column floor

/-- Which proposals can the coordinator allow? With `free` it can
choose a fresh proposal. Only a fast round can invite direct proposals. -/
inductive Permission (α : Type) where
  | free
  | only (value : α)
  deriving DecidableEq, Repr

def Quorums.needed (q : Quorums) (round : Ballot) : Nat :=
  match kind round with
  | .classic => q.classic.acceptCount
  | .fast => q.fastCount

variable {α : Type}

def Permission.allows [DecidableEq α] (rule : Permission α) (value : α) : Bool :=
  match rule with
  | .free => true
  | .only name => decide (value = name)

def report (replies : List (Promise α)) (peer : Peer) : Option (Vote α) :=
  (replies.find? (·.peer == peer)).bind Promise.accepted

/-- Keep one authenticated answer per voter for this round. Check the
whole certificate before looking for a candidate. -/
def Quorums.prepared (q : Quorums) (round : Ballot) (replies : List (Promise α)) : Bool :=
  q.valid && Promise.validBatch q.classic.peers round replies &&
    q.classic.prepareCount ≤ q.classic.count (replies.map Promise.peer)

variable [DecidableEq α]

/-- Lamport, *Fast Paxos*, Figure 2. Unanimity at the highest round
settles the question. Two different votes there require a fast round.
Try each name in that round with every missing voter on its side. -/
def Quorums.pick (q : Quorums) (replies : List (Promise α)) (best : Vote α) :
    Option (Permission α) :=
  let votes := (replies.filterMap Promise.accepted).filter (·.ballot == best.ballot)
  if votes.all (· == best) then some (.only best.value)
  else if kind best.ballot = .classic then none
  else
    let possible := q.possible (replies.map Promise.peer) (report replies)
    match votes.find? possible with
    | some v => some (.only v.value)
    | none => some .free

/-- `none` rejects the certificate. A valid prepare with no votes
leaves the coordinator free to choose. -/
def Quorums.recover (q : Quorums) (round : Ballot) (replies : List (Promise α)) :
    Option (Permission α) :=
  if q.prepared round replies then
    match highest (replies.filterMap Promise.accepted) with
    | none => some .free
    | some best => q.pick replies best
  else none

/-- Count matching saves in one round. Two customers may have votes
in a fast round. Each needs a full fast quorum to claim the drawing. -/
def Quorums.learned (q : Quorums) (vote : Vote α) (replies : List (Peer × Vote α)) : Bool :=
  q.valid && vote.ballot != 0 &&
    q.needed vote.ballot ≤ q.classic.count (supporters vote replies)

/-- A owns rounds 1 and 2. B owns 3 and 4. Cycle through the fixed
membership in order. Each coordinator can start a fresh classic round
after a collision. -/
def Quorums.owner (q : Quorums) (round : Ballot) : Peer :=
  let index := ((round.toNat - 1) / 2) % q.classic.peers.length
  q.classic.peers[index]?.getD 0

/-- Save the promise before answering. The coordinator saves its own
promise before asking for any others. -/
def Quorums.prepare (q : Quorums) (peer sender : Peer) (round : Ballot) (disk : Acceptor α) :
    Option (Acceptor α) :=
  if q.valid && q.classic.peers.contains peer && sender == q.owner round then
    disk.prepare round
  else none

/-- The coordinator can invite direct proposals in a free fast round.
A classic round needs one name. A forced choice already has one. -/
def Quorums.invite (q : Quorums) (coordinator : Peer) (round : Ballot)
    (replies : List (Promise α)) (fresh : Option α) : Option (Permission α) :=
  if coordinator != q.owner round then none
  else
    match q.recover round replies with
    | none => none
    | some (.only name) => some (.only name)
    | some .free =>
      match fresh with
      | some name => some (.only name)
      | none => if kind round == .fast then some .free else none

/-- Authenticate the invitation from `sender` for this round. With
`free` the value comes straight from a customer. Save the returned
disk before reporting the vote. A repeat must name the same value. -/
def Quorums.cast (q : Quorums) (peer sender : Peer) (disk : Acceptor α)
    (invitation : Permission α) (vote : Vote α) : Option (Acceptor α) :=
  if q.valid && q.classic.peers.contains peer && sender == q.owner vote.ballot &&
      (kind vote.ballot == .fast || invitation != .free) && invitation.allows vote.value then
    disk.accept 1 vote
  else none

end QuorumKit.Paxos.Fast
