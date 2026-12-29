/-!
# What can two readers see at the same position?

One reader sees [Dave, Steve]. Another sees [Dave, Steve, Shirley].
The first list is a prefix of the second. Now try [Dave, Shirley].
The readers disagree at the second position. Neither list can extend
the other.

`PrefixAgreement` asks this question about every pair of committed
lists. The order in which the readers report them makes no difference.
For the Raft argument see §5.4.3 of the
[Raft paper](https://raft.github.io/raft.pdf).
-/

namespace QuorumKit.Specification

variable {α : Type u}

def PrefixAgreement (observed : List (List α)) : Prop :=
  ∀ a ∈ observed, ∀ b ∈ observed, a <+: b ∨ b <+: a

private theorem matching_entries {a b : List α} {offset : Nat} {x y : α}
    (shared : a <+: b) (first : a[offset]? = some x) (second : b[offset]? = some y) : x = y := by
  have fits := (List.getElem?_eq_some_iff.mp first).choose

  -- Write the longer list as a prefix followed by a suffix. The offset falls inside the
  -- prefix, so both lookups stop there.
  obtain ⟨suffix, split⟩ := shared
  rw [← split, List.getElem?_append_left fits, first] at second
  exact Option.some.inj second

/-- Every position that both lists cover holds the same entry. -/
theorem PrefixAgreement.entries_agree {observed : List (List α)} (agreement : PrefixAgreement observed)
    {a b : List α} (first : a ∈ observed) (second : b ∈ observed)
    {offset : Nat} {x y : α} (atA : a[offset]? = some x) (atB : b[offset]? = some y) : x = y := by
  rcases agreement a first b second with before | after
  · exact matching_entries before atA atB
  · exact (matching_entries after atB atA).symm

end QuorumKit.Specification
