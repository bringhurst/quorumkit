import QuorumKit.Paxos

/-!
# Which peer has the command we must copy?

The host holds the command bytes. Give each reported vote its peer number
as a value. Selecting the winning vote then tells the host where to look.
Only the ballot numbers affect the choice in `highest`.
-/

namespace QuorumKit.Paxos.Native

/-- Peer numbers double as indexes into the host's command table. -/
def group (size prepares accepts : UInt64) : Configuration :=
  ⟨(List.range size.toNat).map UInt64.ofNat, prepares.toNat, accepts.toNat⟩

@[export quorumkit_lean_paxos_valid]
def valid (size prepares accepts : UInt64) : Bool :=
  validCounts size.toNat prepares.toNat accepts.toNat

@[export quorumkit_lean_paxos_prepare]
def prepare (promised ballot : Ballot) : Bool :=
  let disk : Acceptor Unit := { promised }
  (disk.prepare ballot).isSome

@[export quorumkit_lean_paxos_accept]
def accept (promised previous ballot : Ballot) (sameValue : Bool) : Bool :=
  canAccept promised previous ballot sameValue

@[export quorumkit_lean_paxos_promise]
def promise (peer ballot previous : UInt64) : Promise Peer :=
  ⟨peer, ballot, if previous == 0 then none else some ⟨previous, peer⟩⟩

@[export quorumkit_lean_paxos_select]
def select (size prepares accepts ballot : UInt64) (answers : Array (Promise Peer)) : UInt64 :=
  let c := group size prepares accepts
  -- Peers occupy [0, size). Reserve size for a fresh command and max for failure.
  match propose c ballot answers.toList size with
  | none => UInt64.ofNat (UInt64.size - 1)
  | some vote => vote.value

@[export quorumkit_lean_paxos_learned]
def chosen (size prepares accepts mask : UInt64) : Bool :=
  let c := group size prepares accepts
  let peers := c.peers.filter fun peer => mask &&& ((1 : UInt64) <<< peer) != 0
  c.hasAcceptQuorum peers

end QuorumKit.Paxos.Native
