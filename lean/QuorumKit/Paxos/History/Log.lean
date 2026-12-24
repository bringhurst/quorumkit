import QuorumKit.Paxos.History.Agreement
import QuorumKit.Specification.ReplicatedLog

/-!
# Can the printer skip a hole?

The printer learns the command in slot 2 before slot 1. It can save that
news. To print a receipt it must first apply slot 1. This page connects
that rule to the same prefix property used for Raft.
-/

namespace QuorumKit.Paxos.History.Execution

variable {α : Type} [DecidableEq α] (run : Execution α)

/-- Slots start at one. A reader observes only the consecutive commands
for which it has learned a decision. Ballot numbers can differ on replay. -/
def Applied (commands : List α) : Prop :=
  ∀ i value, commands[i]? = some value → ∃ ballot, run.Chosen (i + 1) ⟨ballot, value⟩

private theorem shorter_prefix {a b : List α} (left : run.Applied a) (right : run.Applied b)
    (shorter : a.length ≤ b.length) : a <+: b := by
  apply List.prefix_iff_getElem.mpr
  refine ⟨shorter, ?_⟩
  intro i inside
  have fits := Nat.lt_of_lt_of_le inside shorter
  obtain ⟨_, first⟩ := left i a[i] (List.getElem?_eq_getElem inside)
  obtain ⟨_, second⟩ := right i b[i] (List.getElem?_eq_getElem fits)
  exact run.agreement first second

theorem prefix_agreement {observed : List (List α)} (applied : ∀ xs ∈ observed, run.Applied xs) :
    Specification.PrefixAgreement observed := by
  intro a first b second
  rcases Nat.le_total a.length b.length with shorter | shorter
  · exact Or.inl (run.shorter_prefix (applied a first) (applied b second) shorter)
  · exact Or.inr (run.shorter_prefix (applied b second) (applied a first) shorter)

end QuorumKit.Paxos.History.Execution
