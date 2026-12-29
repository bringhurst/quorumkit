import QuorumKit.BPCon.History.Refinement
import QuorumKit.Specification.Consensus

/-!
# Can Alice and Bob trust different signers?

Alice sees ABD in ballot one. Bob sees ACD in ballot two. Even a faulty
B can appear on a receipt. Apply the one-drawing contract to the names
learned from those votes. See *Byzantizing Paxos by Refinement*, §8.
-/

namespace QuorumKit.BPCon.History

variable {α : Type} [DecidableEq α] {group : Roster} {view : View group}
  {input : α → Prop} {w : World α}

/-- Hide the ballot once the learner has checked the votes. -/
def Evidence (view : View group) (w : World α) (value : α) : Prop :=
  ∃ b, Learned view w ⟨b, value⟩

theorem Run.consensus {ι : Type u} {observed : List (Specification.Decision ι α)}
    (run : Run view input w) (heard : Specification.Announcements (Evidence view w) observed) :
    Specification.Consensus input observed := by
  apply heard.consensus
  · rintro x ⟨_, learned⟩
    exact run.validity learned
  · rintro x y ⟨_, first⟩ ⟨_, second⟩
    exact run.agreement first second

end QuorumKit.BPCon.History
