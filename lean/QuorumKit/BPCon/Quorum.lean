/-!
# Do we need three witnesses or two?

A, B and C report on a drawing with four voters. B can lie. Three
reports cover a quorum of real voters. If two reports tell us the same
old story, at least one teller has to be honest. See Lamport,
*Byzantizing Paxos by Refinement*, §§3 and 5.
-/

namespace QuorumKit.BPCon

abbrev Peer := Nat
abbrev Ballot := Nat

/-- The authorized identities stay fixed for one drawing. The caller
checks the origin of each statement before passing in its signer. -/
structure Roster where
  peers : List Peer
  faults : Nat

namespace Roster

def valid (group : Roster) : Bool :=
  decide (group.peers.Nodup ∧ group.peers.length = 3 * group.faults + 1)

/-- Reject evidence from outsiders and repeated signers before using
it in a certificate. -/
def eligible (group : Roster) (signers : List Peer) : Bool :=
  group.valid && decide signers.Nodup && signers.all group.peers.contains

def check (group : Roster) (needed : Nat) (signers : List Peer) : Bool :=
  group.eligible signers && decide (needed ≤ group.peers.countP signers.contains)

def quorum (group : Roster) (signers : List Peer) : Bool :=
  group.check (2 * group.faults + 1) signers

def witnesses (group : Roster) (signers : List Peer) : Bool :=
  group.check (group.faults + 1) signers

end Roster
end QuorumKit.BPCon
