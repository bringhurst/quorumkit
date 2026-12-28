import QuorumKit.Sharding.Selection

/-!
# Does a join shuffle the other groups?

If group 8 beat group 3 yesterday, adding group 11 cannot give that
key to 3. The scores of 8 and 3 stay fixed. A tie uses the same ID.
-/

namespace QuorumKit.Sharding
variable {score : Nat → Nat} {groups : List Nat} {selected newWinner : Nat}

theorem winner (won : rendezvous score groups = some selected) :
    selected ∈ groups ∧ ∀ group ∈ groups, prefers score selected group := by
  induction groups generalizing selected with
  | nil => contradiction
  | cons group remaining rankRest =>
    rw [rendezvous] at won
    cases selection : rendezvous score remaining with
    | none =>
      have empty : remaining = [] := by
        cases remaining with
        | nil => rfl
        | cons candidate candidates =>
          rw [rendezvous] at selection
          split at selection <;> contradiction
      simp [selection] at won
      simp [empty, won, prefers]
    | some best =>
      obtain ⟨member, top⟩ := rankRest selection
      rw [selection] at won
      by_cases first : prefers score group best
      · have same : group = selected := by simpa [first] using won
        subst selected
        refine ⟨List.mem_cons_self, ?_⟩
        intro candidate eligible
        rcases List.mem_cons.mp eligible with rfl | rest
        · simp [prefers]
        · have next := top candidate rest
          unfold prefers at first next ⊢
          omega
      · have same : best = selected := by simpa [first] using won
        subst selected
        refine ⟨List.mem_cons_of_mem _ member, ?_⟩
        intro candidate eligible
        rcases List.mem_cons.mp eligible with rfl | rest
        · unfold prefers at first ⊢
          omega
        · exact top candidate rest

/-- Each winner outranks the other if both took part in both runs. -/
theorem stable {next : List Nat} (old : rendezvous score groups = some selected)
    (new : rendezvous score next = some newWinner) (stayed : selected ∈ next) (already : newWinner ∈ groups) :
    selected = newWinner := by
  have previous := (winner old).2 newWinner already
  have current := (winner new).2 selected stayed
  unfold prefers at previous current
  omega

end QuorumKit.Sharding
