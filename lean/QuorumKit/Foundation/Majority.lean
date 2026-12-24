/-!
# Strict majorities

A and B vote yes. B and C vote yes in a second poll. Can we avoid B
by picking two different pairs? Try adding the two counts. Four yeses
spread over three places have to share a place.

Count each position once. A caller counting people should put each
person on the list once. See the election argument in §5.2 of the
[Raft paper](https://raft.github.io/raft.pdf).
-/

namespace QuorumKit.Foundation

variable {α : Type u}

abbrev hasMajority (voters : List α) (votes : α → Bool) : Bool :=
  decide (voters.length < 2 * voters.countP votes)

theorem hasMajority_mono (voters : List α) (first second : α → Bool)
    (extend : ∀ voter, first voter = true → second voter = true)
    (majority : hasMajority voters first = true) : hasMajority voters second = true := by
  have counts : voters.countP first ≤ voters.countP second :=
    List.countP_mono_left fun voter _ vote => extend voter vote
  simp only [hasMajority, decide_eq_true_eq] at majority ⊢
  omega

/-- Without a shared voter, each peer contributes at most one vote to the
sum of the two counts. -/
private theorem disjoint_votes_fit (voters : List α) (a b : α → Bool)
    (disjoint : ∀ id ∈ voters, ¬ (a id = true ∧ b id = true)) :
    voters.countP a + voters.countP b ≤ voters.length := by
  induction voters with
  | nil => simp
  | cons id tail ih =>
    -- The tail fits by induction. The head has room for one more yes.
    have rest := ih (fun peer member => disjoint peer (List.mem_cons_of_mem id member))
    have head := disjoint id (by simp)
    cases av : a id <;> cases bv : b id <;> simp [av, bv] at head ⊢ <;> omega

/-- If two counts add up to more than the number of positions, some
position counted twice. The two counts can differ. -/
theorem counts_intersect (voters : List α) (a b : α → Bool)
    (overlap : voters.length < voters.countP a + voters.countP b) :
    ∃ id ∈ voters, a id = true ∧ b id = true := by
  apply Classical.byContradiction
  intro absent
  exact Nat.not_lt_of_ge (disjoint_votes_fit voters a b
    (fun id member both => absent ⟨id, member, both⟩)) overlap

/-- Two strict majorities sum to more than the voter count. -/
theorem majorities_intersect (voters : List α) (a b : α → Bool)
    (first : hasMajority voters a = true) (second : hasMajority voters b = true) :
    ∃ id ∈ voters, a id = true ∧ b id = true := by
  apply counts_intersect
  simp [hasMajority] at first second
  omega

end QuorumKit.Foundation
