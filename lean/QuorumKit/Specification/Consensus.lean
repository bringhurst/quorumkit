/-!
# What can two applicants learn from one drawing?

Alice hears the winner in ballot one. Bob hears it from a second desk
in ballot four. The receipts can list different voters. The name
must agree and someone must have proposed it for this drawing.

See Lamport, *Paxos Made Simple*, §2.1 and *Byzantizing Paxos by
Refinement*, §8. This is a safety contract. The list can be empty.
-/

namespace QuorumKit.Specification

/-- One announcement to a correct learner. Give a learner the same
identity after restart if its receipt record survives the restart. -/
structure Decision (ι : Type u) (α : Type v) where
  learner : ι
  value : α
  deriving DecidableEq, Repr

variable {ι : Type u} {α : Type v}

/-- A learner announces at most once. Each announcement names a real
proposal and all announcements for this drawing agree. -/
structure Consensus (proposed : α → Prop) (observed : List (Decision ι α)) : Prop where
  integrity : (observed.map Decision.learner).Nodup
  origin : ∀ d ∈ observed, proposed d.value
  agreement : ∀ a ∈ observed, ∀ b ∈ observed, a.value = b.value

/-- Admit only authorized proposals and every winner has
authorization. The application decides which proposals to admit. -/
theorem Consensus.validity {proposed valid : α → Prop} {observed : List (Decision ι α)}
    (safe : Consensus proposed observed) (admission : ∀ value, proposed value → valid value)
    {d : Decision ι α} (heard : d ∈ observed) : valid d.value :=
  admission _ (safe.origin d heard)

/-- Model the learner's first announcement. The protocol explains
which votes count. Keep the newest announcement first. Read the votes
as often as needed. A second reading makes no new announcement. -/
inductive Announcements (evidence : α → Prop) : List (Decision ι α) → Prop where
  | empty : Announcements evidence []
  | tell {prior} (before : Announcements evidence prior) (learner : ι) (value : α)
      (first : learner ∉ prior.map Decision.learner) (checked : evidence value) :
      Announcements evidence (⟨learner, value⟩ :: prior)

theorem Announcements.consensus {evidence proposed : α → Prop} {observed : List (Decision ι α)}
    (heard : Announcements evidence observed) (origin : ∀ x, evidence x → proposed x)
    (same : ∀ x y, evidence x → evidence y → x = y) : Consensus proposed observed := by
  have recorded : (observed.map Decision.learner).Nodup ∧ ∀ d ∈ observed, evidence d.value := by
    induction heard with
    | empty => simp
    | tell _ _ _ first checked ih =>
      exact ⟨List.nodup_cons.mpr ⟨first, ih.1⟩, by simpa using And.intro checked ih.2⟩

  exact ⟨recorded.1, fun d member => origin _ (recorded.2 d member),
    fun a left b right => same _ _ (recorded.2 a left) (recorded.2 b right)⟩

end QuorumKit.Specification
