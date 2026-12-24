import QuorumKit.Paxos.Ballot
import QuorumKit.Paxos.Quorum

/-!
# Can the new cashier sell Shirley?

A reports Steve at ballot 5. B reports Moon at ballot 2. Even if B's
answer arrives last, the cashier must propose Steve. A quorum might have
chosen Steve just before the power cut. See Lamport, *Paxos Made Simple*,
§2.2, rule P2c. Ask this question separately for every slot.
-/

namespace QuorumKit.Paxos

variable {α : Type}

/-- The answer to one prepare, projected onto one slot. -/
structure Promise (α : Type) where
  peer : Peer
  ballot : Ballot
  accepted : Option (Vote α)
  deriving DecidableEq, Repr

def highest : List (Vote α) → Option (Vote α)
  | [] => none
  | vote :: rest =>
    match highest rest with
    | none => some vote
    | some best => if best.ballot < vote.ballot then some vote else some best

/-- Use replies for this ballot alone. A proposer owns its ballot and
issues at most one value per slot, even after a timeout. -/
def propose (c : Configuration) (ballot : Ballot) (replies : List (Promise α)) (fresh : α) :
    Option (Vote α) :=
  -- Check every reply before selecting the highest vote. An outsider must
  -- not influence the result even when enough members answered.
  let current := replies.all fun r => r.ballot == ballot && c.peers.contains r.peer
  if c.valid && ballot != 0 && current && c.prepareCount ≤ c.count (replies.map Promise.peer) then
    let best := highest (replies.filterMap Promise.accepted)
    some ⟨ballot, (best.map Vote.value).getD fresh⟩
  else none

/-- Every issued value comes from the highest reported vote or an empty slot. -/
theorem proposal_source {c : Configuration} {replies : List (Promise α)} {fresh : α} {p : Vote α}
    (issued : propose c p.ballot replies fresh = some p) :
    c.prepareCount ≤ c.count (replies.map Promise.peer) ∧
    p.value = ((highest (replies.filterMap Promise.accepted)).map Vote.value).getD fresh := by
  simp [propose] at issued
  exact ⟨issued.1.2, (congrArg Vote.value issued.2).symm⟩

end QuorumKit.Paxos
