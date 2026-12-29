import QuorumKit.ABD.Tag

/-!
# Can we acknowledge a write after the sign changes again?

Bob copies (7, Steve) back to a server that already has (8, Gale).
Keeping eight gives Bob the confirmation he needs. The next reader will find
seven or later. See the propagate action in Lynch and Shvartsman, §4.1.
-/

namespace QuorumKit.ABD

structure Cell (α : Type) where
  tag : Tag
  value : α
  deriving DecidableEq, Repr

namespace Cell

variable {α : Type}

def initial (value : α) : Cell α := ⟨Tag.initial, value⟩

/-- An equal tag identifies one byte string. Stop on disagreement.
Save the result before acknowledging the incoming pair. -/
def install [DecidableEq α] (disk incoming : Cell α) : Option (Cell α) :=
  if disk.tag < incoming.tag then some incoming
  else if disk.tag = incoming.tag ∧ disk.value ≠ incoming.value then none
  else some disk

variable [DecidableEq α] {disk incoming saved : Cell α}

theorem installed (ok : disk.install incoming = some saved) :
    (saved = disk ∨ saved = incoming) ∧ disk.tag ≤ saved.tag ∧ incoming.tag ≤ saved.tag := by
  unfold install at ok
  split at ok
  · next newer =>
      cases ok
      exact ⟨Or.inr rfl, Tag.le_of_lt newer, Tag.le_refl _⟩
  · next older =>
      split at ok
      · contradiction
      cases ok
      exact ⟨Or.inl rfl, Tag.le_refl _, Tag.le_of_not_lt older⟩

end Cell
end QuorumKit.ABD
