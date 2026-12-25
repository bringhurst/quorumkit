import QuorumKit.Paxos.Acceptor
import QuorumKit.Paxos.Proposer

/-!
# What did B send to C?

A, B and C vote in that order. B saves Steve and loses power. Can A
skip B and send its own vote straight to C? C expects the prefix [A, B]
from B. Changing the path needs a fresh ballot and another prepare.

Follow Marandi et al., [Ring Paxos](https://arxiv.org/abs/1401.6015),
§§4.3–4.4, Algorithm 3. Start with one slot. Send the complete value
on every hop. Only the final voter can start the decision trip.
-/

namespace QuorumKit.Paxos.Ring

/-- Start at the coordinator. The voters form a majority of the fixed
membership. The rest of the route carries the decision back to them. -/
structure Route where
  group : String
  ballot : Ballot
  voters : List Peer
  relays : List Peer
  deriving DecidableEq, Repr

namespace Route

def coordinator (route : Route) (config : Configuration) : Peer :=
  UInt64.ofNat ((route.ballot.toNat - 1) % config.peers.length)

def valid (route : Route) (name : String) (config : Configuration) : Bool :=
  let path := route.voters ++ route.relays
  let majority := config.peers.length / 2 + 1
  name != "" && route.group == name && route.ballot != 0 &&
    config.prepareCount == majority && config.acceptCount == majority &&
    route.voters.length == majority && route.voters.head? == some (route.coordinator config) &&
    decide path.Nodup && path.all (config.peers.contains ·) &&
    config.hasAcceptQuorum route.voters

/-- The sender names each vote in order. A replay reaches the same
position. A loop or a missing voter cannot advance the prefix. -/
def nextVoter (route : Route) (passed : List Peer) : Option Peer :=
  if route.voters.take passed.length = passed then route.voters[passed.length]? else none

/-- After C decides, D and E relay the news to A and B. The trip stops
at B, the predecessor of the voter that announced the decision. -/
def announcements (route : Route) : List Peer := route.relays ++ route.voters.dropLast

end Route

/-- Save the path with the promise. Preserve both across a restart. -/
structure Disk (α : Type) where
  acceptor : Acceptor α := {}
  pinned : Option Route := none

/-- One drawing uses slot one. The owner binds the whole value to that
slot and ballot. A peer authenticates its immediate sender separately. -/
structure Packet (α : Type) where
  route : Route
  owner : Peer
  slot : Slot
  vote : Vote α
  passed : List Peer
  deriving DecidableEq, Repr

variable {α : Type}

/-- Ask the voting segment directly in phase one. A positive reply
carries the prior vote in slot one. Wait for the save before sending it. -/
def Disk.prepare (disk : Disk α) (name : String) (config : Configuration) (peer sender : Peer)
    (route : Route) : Option (Disk α) := do
  guard (route.valid name config && sender == route.coordinator config && route.voters.contains peer)
  let next ← disk.acceptor.prepare route.ballot
  return ⟨next, some route⟩

/-- Put the replies in voting order. The coordinator freezes this table
once. A later prepare uses a new ballot even if the path stays the same. -/
def Route.select (route : Route) (name : String) (config : Configuration)
    (replies : List (Promise α)) (fresh : α) : Option (Vote α) := do
  guard (route.valid name config && replies.map Promise.peer == route.voters)
  propose config route.ballot replies fresh

def Packet.matches (packet : Packet α) (name : String) (config : Configuration) : Bool :=
  packet.route.valid name config && packet.owner == packet.route.coordinator config &&
    packet.slot == 1 && packet.vote.ballot == packet.route.ballot

/-- The coordinator uses `none` for the local first vote. Each later
voter checks the sender against its own predecessor. -/
def Packet.expected (packet : Packet α) (name : String) (config : Configuration)
    (peer : Peer) (sender : Option Peer) : Bool :=
  packet.matches name config && packet.passed.getLast? == sender &&
    packet.route.nextVoter packet.passed == some peer

/-- Return the disk to publish and the packet that can follow the save.
Only a locally prepared route can spend a vote. -/
def Disk.advance [DecidableEq α] (disk : Disk α) (name : String) (config : Configuration)
    (peer : Peer) (sender : Option Peer) (packet : Packet α) : Option (Disk α × Packet α) := do
  guard (disk.pinned == some packet.route && disk.acceptor.promised == packet.route.ballot &&
    packet.expected name config peer sender)
  let next ← disk.acceptor.accept packet.slot packet.vote
  return ({ disk with acceptor := next }, { packet with passed := packet.passed ++ [peer] })

/-- Only the final voter can announce a full prefix after its save.
The chain of honest sends gives this check its meaning. -/
def Packet.complete (packet : Packet α) (name : String) (config : Configuration) (peer : Peer) : Bool :=
  packet.matches name config && packet.passed == packet.route.voters &&
    packet.passed.getLast? == some peer

/-- A decision comes from the terminal voter or a relay. Stop when
there is no successor left on the decision trip. -/
def Packet.notice (packet : Packet α) (name : String) (config : Configuration)
    (peer sender : Peer) : Bool :=
  match packet.route.voters.getLast? with
  | none => false
  | some last =>
    let path := last :: packet.route.announcements
    packet.complete name config last &&
      (path.dropWhile (· != sender))[1]? == some peer

end QuorumKit.Paxos.Ring
