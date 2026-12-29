/-!
# Can west commit a fee transfer and east abort it?

West has committed. East is still waiting for a reply. This is safe
if both groups prepared first and east can learn only commit.
Check every prefix of one transaction. A group may have no answer.

See Gray and Lamport, Consensus on Transaction Commit, §2. This covers
the decision. Readers need a separate rule for when changes appear.
-/

namespace QuorumKit.Specification

/-- Fix one transaction ID and its participants. `learned` reads a
participant's durable answer. `prepared` records a completed prepare. -/
structure AtomicCommit {Outcome : Type} (commit : Outcome) (groups : List Nat)
    (prepared : Nat → Prop) (learned : Nat → Option Outcome) : Prop where
  member : ∀ group outcome, learned group = some outcome → group ∈ groups
  agreement : ∀ group otherGroup outcome otherOutcome,
    learned group = some outcome → learned otherGroup = some otherOutcome → outcome = otherOutcome
  ready : ∀ group, learned group = some commit → ∀ otherGroup ∈ groups, prepared otherGroup

/-- Recovery and further steps cannot change a terminal answer. -/
def Stable {Outcome : Type} (before after : Nat → Option Outcome) : Prop :=
  ∀ group outcome, before group = some outcome → after group = some outcome

theorem Stable.trans {Outcome : Type} {start middle finish : Nat → Option Outcome}
    (first : Stable start middle) (second : Stable middle finish) :
    Stable start finish := fun group outcome learned => second group outcome (first group outcome learned)

end QuorumKit.Specification
