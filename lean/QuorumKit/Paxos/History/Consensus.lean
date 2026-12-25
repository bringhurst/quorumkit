import QuorumKit.Paxos.History.Delivery
import QuorumKit.Specification.Consensus

/-!
# Who first proposed the winning name?

C recovers Steve from B's vote. B copied it from A. Did A hear it
from a customer or from a still earlier voter? Follow the name until
the owner had to use a fresh proposal. See *Paxos Made Simple*, §2.2.
-/

namespace QuorumKit.Paxos.History

variable {α : Type} [DecidableEq α] {s : Slot}

namespace Execution

variable (run : Execution α)

/-- An owner issued the value in a ballot that had to use a fresh
input. `Execution.prepare` gives at least one such prepare table.
In a log this input can also be the leader's no-op for a hole. -/
def Offered (s : Slot) (value : α) : Prop :=
  ∃ v, run.issued s v ∧ v.value = value ∧ ∀ replies fresh,
    (∀ r ∈ replies, Reported run.logs s v.ballot r) →
    propose run.config v.ballot replies fresh = some v →
    replies.filterMap Promise.accepted = [] ∧ fresh = value

/-- At the first issue of this name, an occupied prepare table would
point back to an even earlier issue of the same name. -/
theorem origin {v : Vote α} (sent : run.issued s v) : run.Offered s v.value := by
  by_cases prior : ∃ w, run.issued s w ∧ w.ballot < v.ballot ∧ w.value = v.value
  · obtain ⟨w, issued, earlier, same⟩ := prior
    exact same ▸ origin issued

  refine ⟨v, sent, rfl, ?_⟩
  intro replies fresh genuine selected
  have value := (proposal_source selected).2
  cases top : highest (replies.filterMap Promise.accepted) with
  | none => exact ⟨highest_empty top, by simpa [top] using value.symm⟩
  | some best =>
    obtain ⟨row, present, vote⟩ := List.mem_filterMap.mp (highest_spec top).1
    obtain ⟨image, saved, slot⟩ := genuine row present
    obtain ⟨old, earlier⟩ := ((run.recorded row.peer).report saved).origin s best (slot.trans vote)
    exact False.elim (prior ⟨best, run.source _ _ _ old, earlier, by simpa [top] using value.symm⟩)
termination_by v.ballot.toNat
decreasing_by exact UInt64.lt_iff_toNat_lt.mp earlier

end Execution

/-- One announcement for one position. The learner can hear about it
before earlier positions arrive. Printing a log still needs the prefix. -/
def Evidence (group : Configuration) (state : State α) (s : Slot) (value : α) : Prop :=
  ∃ inbox applied ballot, Delivery group state inbox applied ∧ (s, ⟨ballot, value⟩) ∈ inbox

theorem Reached.consensus {ι : Type u} {group : Configuration} {state : State α}
    {observed : List (Specification.Decision ι α)} (run : Reached group state)
    (heard : Specification.Announcements (Evidence group state s) observed) :
    Specification.Consensus (run.execution.Offered s) observed := by
  have chosen : ∀ x, Evidence group state s x → ∃ b, run.execution.Chosen s ⟨b, x⟩ := by
    rintro x ⟨_, _, b, delivery, member⟩
    exact ⟨b, (delivery.sound run).1 _ _ member⟩

  apply heard.consensus
  · intro x evidence
    obtain ⟨_, win⟩ := chosen x evidence
    exact run.execution.origin (run.execution.chosen_issued win)
  · intro x y first second
    obtain ⟨_, a⟩ := chosen x first
    obtain ⟨_, b⟩ := chosen y second
    exact run.execution.agreement a b

end QuorumKit.Paxos.History
