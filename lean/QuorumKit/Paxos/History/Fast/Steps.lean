import QuorumKit.Paxos.History.Fast

/-!
# Can a restart reopen the same round?

A sends an invitation and loses power. B hears from Alice first. C hears
from Bob first. A restarts and hears another promise. Can it send a new
invitation for the old round? Look for a pending prepare on A.

See Lamport, *Fast Paxos*, §§3.1–3.3. Recovery uses a new classic
prepare. Every round starts with a save on the coordinator's own disk.
-/

namespace QuorumKit.Paxos.History.Fast

open QuorumKit.Paxos.Fast

/-- Only the pending round and the acceptor disk are local state.
The history keeps old invitations for delayed delivery and the promises
and votes behind them. A failed save can leave either adjacent disk. -/
structure World (α : Type) where
  logs : Peer → Local α := fun _ => {}
  pending : Peer → Option Ballot := fun _ => none
  sent : List (Ballot × Permission α) := []

namespace World

variable {α : Type}

def wait (w : World α) (peer : Peer) (round : Option Ballot) : World α :=
  { w with pending := fun p => if p = peer then round else w.pending p }

def promise (w : World α) (q : Quorums) (peer : Peer) (b : Ballot) (disk : Acceptor α) : World α :=
  let before := w.logs peer
  let next := { before with disk, promises := (b, before.disk) :: before.promises }
  let active := if peer = q.owner b then some b else none
  { w.wait peer active with logs := fun p => if p = peer then next else w.logs p }

def send (w : World α) (peer : Peer) (b : Ballot) (message : Permission α) : World α :=
  { w.wait peer none with sent := (b, message) :: w.sent }

def vote (w : World α) (peer : Peer) (v : Vote α) (disk : Acceptor α) : World α :=
  let before := w.logs peer
  let next := { before with disk, votes := (1, v) :: before.votes }
  { w with logs := fun p => if p = peer then next else w.logs p }

end World

variable {α : Type} [DecidableEq α]

/-- `proposed` names the applicant's possible inputs. A direct vote
needs an applicant's proposal and a genuine invitation for that round.
A coordinator can send once while waiting. A restart clears that right. -/
inductive Run (q : Quorums) (proposed : α → Prop) : World α → Prop where
  | start (valid : q.valid = true) : Run q proposed {}
  | prepare {w} (prior : Run q proposed w) (peer : Peer) (b : Ballot) (disk : Acceptor α)
      (started : peer = q.owner b ∨ ∃ image, (b, image) ∈ (w.logs (q.owner b)).promises)
      (saved : q.prepare peer (q.owner b) b (w.logs peer).disk = some disk) :
      Run q proposed (w.promise q peer b disk)
  | invite {w} (prior : Run q proposed w) (b : Ballot) (replies : List (Promise α))
      (fresh : Option α) (message : Permission α) (waiting : w.pending (q.owner b) = some b)
      (genuine : ∀ r ∈ replies, Reported w.logs 1 b r)
      (input : ∀ name, fresh = some name → proposed name)
      (selected : q.invite (q.owner b) b replies fresh = some message) :
      Run q proposed (w.send (q.owner b) b message)
  | vote {w} (prior : Run q proposed w) (peer : Peer) (v : Vote α) (message : Permission α)
      (disk : Acceptor α) (delivered : (v.ballot, message) ∈ w.sent)
      (direct : message = .free → proposed v.value)
      (saved : q.cast peer (q.owner v.ballot) (w.logs peer).disk message v = some disk) :
      Run q proposed (w.vote peer v disk)
  | restart {w} (prior : Run q proposed w) (peer : Peer) : Run q proposed (w.wait peer none)

end QuorumKit.Paxos.History.Fast
