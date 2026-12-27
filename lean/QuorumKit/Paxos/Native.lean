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

/-- Reserve one row per voter at its first reply. Close the table
as soon as it fills. Wait for the last page of every row before
selecting a value. -/
@[export quorumkit_lean_paxos_prepare_full]
def prepareFull (size prepares accepts rows : UInt64) : Bool :=
  valid size prepares accepts && rows == prepares

/-- Pick the first row that offers the greatest cut. Return the row
count when the local checkpoint already covers every offer. -/
@[export quorumkit_lean_paxos_checkpoint_source]
def checkpointSource (here : UInt64) (cuts : Array UInt64) : UInt64 :=
  let slots := cuts.toList.map UInt64.toNat
  let through := greatestCut slots

  if here.toNat ≥ 2^63 ∨ through ≥ 2^63 then UInt64.ofNat (UInt64.size - 1)
  else if through ≤ here.toNat then cuts.size.toUInt64
  else (slots.idxOf through).toUInt64

@[export quorumkit_lean_paxos_next_ballot]
def nextBallot (size peer floor : UInt64) : Ballot :=
  Ballot.next size.toNat peer.toNat floor

@[export quorumkit_lean_paxos_ballot_owner]
def ballotOwner (size ballot : UInt64) : Peer :=
  Ballot.owner size.toNat ballot

@[export quorumkit_lean_paxos_prepare]
def prepare (promised ballot : Ballot) : Bool :=
  let disk : Acceptor Unit := { promised }
  (disk.prepare ballot).isSome

def actionCode : Journal.Action → UInt8
  | .refuse => 0
  | .reply => 1
  | .save => 2

@[export quorumkit_lean_paxos_check_vote]
def checkVote (cut slot promised previous ballot : UInt64) (sameEntry : Bool) : UInt8 :=
  actionCode (Journal.checkVote cut.toNat slot.toNat promised previous ballot sameEntry)

@[export quorumkit_lean_paxos_cursor_valid]
def cursorValid (base sequence bytes : UInt64) : Bool :=
  Journal.Cursor.valid ⟨base.toNat, sequence.toNat, bytes.toNat⟩

@[export quorumkit_lean_paxos_plan_save]
def planSave (base sequence bytes size : UInt64) : Array UInt64 :=
  let current : Journal.Cursor := ⟨base.toNat, sequence.toNat, bytes.toNat⟩
  match current.plan size.toNat with
  | none => #[]
  | some p => #[p.base.toUInt64, p.sequence.toUInt64, p.bytes.toUInt64]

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

namespace Family

/-- Copy the two ordered tables once. A successful handle carries the
intersection check into every slot that uses this group. -/
@[export quorumkit_lean_paxos_families]
def check (size : UInt64) (prepares accepts : Array UInt64) : Option Families.Checked :=
  let c : Families := ⟨size.toNat, prepares.toList, accepts.toList⟩
  if valid : c.valid then some ⟨c, valid⟩ else none

@[export quorumkit_lean_paxos_families_prepared]
def prepared (policy : Families.Checked) (mask : UInt64) : Bool :=
  let c := policy.group
  c.covers c.prepares (c.members mask)

@[export quorumkit_lean_paxos_families_learned]
def learned (policy : Families.Checked) (mask : UInt64) : Bool :=
  let c := policy.group
  c.covers c.accepts (c.members mask)

@[export quorumkit_lean_paxos_families_select]
def select (policy : Families.Checked) (ballot : UInt64) (answers : Array (Promise Peer)) : UInt64 :=
  let size := UInt64.ofNat policy.group.size
  match policy.propose ballot answers.toList size with
  | none => UInt64.ofNat (UInt64.size - 1)
  | some vote => vote.value

end Family
end QuorumKit.Paxos.Native
