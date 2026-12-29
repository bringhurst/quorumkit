import QuorumKit.BPCon.Justification

/-!
# Can D vote for Steve after approving Shirley?

D saw a legal 1c for Shirley. A, B and C approved Steve. Try asking
D for its vote before and after it promises a higher ballot. The
three approvals fix the instruction for this ballot. D's promise
determines whether it can still act on that instruction.

See Lamport, *Byzantizing Paxos by Refinement*, §§5 and 6.1. The host
checks the drawing, role, signer and the submitted proposal. Each successful
step must reach disk before the corresponding statement can leave.
-/

namespace QuorumKit.BPCon

/-- A 1c carries the 1b reports that let each recipient check it. -/
structure Permission (α : Type) where
  choice : Choice α
  proof : Justification α
  deriving DecidableEq, Repr

inductive Stage where
  | approval  -- 2av
  | vote      -- 2b
  deriving DecidableEq, Repr

/-- Keep approvals and votes in separate piles. Each signed statement
names one ballot and one value. -/
structure Statement (stage : Stage) (α : Type) where
  peer : Peer
  choice : Choice α
  deriving DecidableEq, Repr

abbrev Approval := Statement .approval
abbrev Vote := Statement .vote

/-- A returning voter needs its highest ballot, last vote and last
approval for each name. Ballot zero marks a new disk. -/
structure Disk (α : Type) where
  floor : Ballot := 0
  vote : Option (Choice α) := none
  approvals : List (Choice α) := []
  deriving DecidableEq, Repr

variable {α : Type} [DecidableEq α]

/-- Check the whole certificate. The host authenticates each statement
before passing its fields to this check. -/
def Roster.matches (group : Roster) {stage : Stage} (choice : Choice α)
    (rows : List (Statement stage α)) : Bool :=
  decide (0 < choice.ballot) && rows.all (fun row => decide (row.choice = choice)) &&
    group.quorum (rows.map Statement.peer)

/-- Only a quorum of matching 2b statements settles the drawing. -/
def Roster.learned (group : Roster) (choice : Choice α) (votes : List (Vote α)) : Bool :=
  group.matches choice votes

namespace Disk

/-- Answer a fresh 1a. Take the report from the disk at promise time. -/
def prepare (disk : Disk α) (peer : Peer) (b : Ballot) : Option (Disk α × Report α) :=
  if disk.floor < b then
    some ({ disk with floor := b }, ⟨peer, b, disk.vote, disk.approvals⟩)
  else none

/-- Keep the newest approval for each name. The floor rules out a
return to a ballot whose approval we have replaced. -/
def remember (disk : Disk α) (v : Choice α) : Disk α :=
  { disk with floor := v.ballot, approvals := v :: disk.approvals.filter (·.name != v.name) }

/-- Approve at most one name in this ballot, even if two permissions
pass the check. -/
def approve (disk : Disk α) (group : Roster) (request : Permission α) : Option (Disk α) :=
  let v := request.choice
  if 0 < v.ballot ∧ disk.floor ≤ v.ballot ∧ (∀ a ∈ disk.approvals, a.ballot < v.ballot) ∧
      request.proof.check group v.ballot v.name then
    some (disk.remember v)
  else none

/-- The matching approvals take the place of PCon's 2a instruction.
A voter need not have sent one of those approvals itself. -/
def cast (disk : Disk α) (group : Roster) (v : Choice α)
    (approvals : List (Approval α)) : Option (Disk α) :=
  if disk.floor ≤ v.ballot ∧ (∀ old ∈ disk.vote, old.ballot < v.ballot) ∧ group.matches v approvals then
    some { disk with floor := v.ballot, vote := some v }
  else none

end Disk
end QuorumKit.BPCon
