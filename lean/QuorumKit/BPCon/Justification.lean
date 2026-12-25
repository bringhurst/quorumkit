import QuorumKit.BPCon.Quorum

/-!
# Should C trust B's report of a vote?

B says it voted for Shirley. A and C report blank notebooks. B can lie.
Ask who else remembers approving Shirley. At least one of two different
witnesses must remember a real permission.

Check a 1c justification with BP3a or BP3c in Lamport, *Byzantizing
Paxos by Refinement*, §5. Use condition (b′): a later approval of the
same name also counts. The host checks each signer's identity, drawing
and message kind before calling these rules.
-/

namespace QuorumKit.BPCon

structure Choice (α : Type) where
  ballot : Ballot
  name : α
  deriving DecidableEq, Repr

/-- One 1b. Keep the highest 2b vote and the highest 2av approval
for each name. Approving a name does not cast a vote. -/
structure Report (α : Type) where
  peer : Peer
  ballot : Ballot
  vote : Option (Choice α)
  approvals : List (Choice α)
  deriving DecidableEq, Repr

variable {α : Type} [DecidableEq α]

namespace Report

def valid (row : Report α) (b : Ballot) : Bool :=
  row.ballot == b && row.vote.all (·.ballot < b) &&
    row.approvals.all (·.ballot < b) && decide (row.approvals.map Choice.name).Nodup

/-- Condition (a) checks the last vote. Every lower vote is older. -/
def fits (row : Report α) (c : Ballot) (name : α) : Bool :=
  row.vote.all fun v => decide (v.ballot < c ∨ (v.ballot = c ∧ v.name = name))

/-- Condition (b′) checks the approval for this particular name. -/
def backs (row : Report α) (c : Ballot) (name : α) : Bool :=
  row.approvals.any fun v => decide (c ≤ v.ballot ∧ v.name = name)

end Report

/-- A leader can cite a prior ballot or use a quorum with no votes.
Take one authenticated 1b per signer. The witnesses for (b′) may
include voters outside the quorum that meets condition (a). -/
structure Justification (α : Type) where
  reports : List (Report α)
  prior : Option Ballot
  deriving DecidableEq, Repr

def Justification.check (proof : Justification α) (group : Roster) (b : Ballot) (name : α) : Bool :=
  let rows := proof.reports
  group.eligible (rows.map Report.peer) && rows.all (·.valid b) &&
    match proof.prior with
    | none => group.quorum ((rows.filter (·.vote.isNone)).map Report.peer)
    | some c => decide (c < b) &&
      group.quorum ((rows.filter (·.fits c name)).map Report.peer) &&
      group.witnesses ((rows.filter (·.backs c name)).map Report.peer)

end QuorumKit.BPCon
