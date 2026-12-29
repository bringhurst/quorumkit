/-!
# Can two registrars pick number eight?

Alice and Bob both see seven on the sign. Give them different writer IDs.
Now (8, A) sorts before (8, B) at every server. This is the tag order in
[Lynch and Shvartsman](https://groups.csail.mit.edu/tds/papers/Lynch/FTCS97.pdf), §4.1.
-/

namespace QuorumKit.ABD

structure Tag where
  counter : Nat
  writer : Nat
  deriving DecidableEq, Repr, Inhabited

namespace Tag

def initial : Tag := ⟨0, 0⟩

instance : LE Tag := ⟨fun a b =>
  a.counter < b.counter ∨ (a.counter = b.counter ∧ a.writer ≤ b.writer)⟩

instance : LT Tag := ⟨fun a b =>
  a.counter < b.counter ∨ (a.counter = b.counter ∧ a.writer < b.writer)⟩

variable {a b c : Tag}

theorem le_iff : a ≤ b ↔ a.counter < b.counter ∨
    (a.counter = b.counter ∧ a.writer ≤ b.writer) := Iff.rfl

theorem lt_iff : a < b ↔ a.counter < b.counter ∨
    (a.counter = b.counter ∧ a.writer < b.writer) := Iff.rfl

instance (a b : Tag) : Decidable (a ≤ b) := decidable_of_iff' _ le_iff

instance (a b : Tag) : Decidable (a < b) := decidable_of_iff' _ lt_iff

theorem le_refl (a : Tag) : a ≤ a := Or.inr ⟨rfl, Nat.le_refl _⟩

theorem trans (ab : a ≤ b) (bc : b ≤ c) : a ≤ c := by
  simp only [le_iff] at ab bc ⊢
  omega

theorem le_of_lt (h : a < b) : a ≤ b := by
  simp only [le_iff, lt_iff] at *
  omega

theorem le_of_not_lt (h : ¬ a < b) : b ≤ a := by
  simp only [le_iff, lt_iff] at *
  omega

theorem cases_le (h : a ≤ b) : a = b ∨ a < b := by
  obtain ⟨_, _⟩ := a
  obtain ⟨_, _⟩ := b
  simp only [le_iff, lt_iff, Tag.mk.injEq] at *
  omega

theorem initial_le (a : Tag) : initial ≤ a := by
  simp only [initial, le_iff]
  omega

/-- Reserve a counter above both the query and any earlier local attempt.
A lost write may still be on its way to a server. -/
def next (observed : Tag) (reserved : Nat) (writer : Nat) : Tag :=
  ⟨max observed.counter reserved + 1, writer⟩

theorem next_after (observed : Tag) (reserved : Nat) (writer : Nat) :
    observed < next observed reserved writer := by
  left
  simp only [next]
  omega

end Tag
end QuorumKit.ABD
