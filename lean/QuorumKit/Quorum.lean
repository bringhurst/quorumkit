/-!
# Quorums

A stable configuration has one voter list. A joint configuration checks
both lists independently. See Raft (ATC 2014), §6 and Figure 11.
-/

namespace QuorumKit

inductive Configuration where
  | stable (voters : List UInt64)
  | joint (oldVoters newVoters : List UInt64)

/-- Count votes by peer ID. Each voter list must contain distinct IDs. -/
def hasMajority (voters : List UInt64) (votes : UInt64 → Bool) : Bool :=
  decide (voters.length < 2 * voters.countP votes)

/-- A joint configuration needs a majority of each voter list. -/
def hasQuorum (configuration : Configuration) (votes : UInt64 → Bool) : Bool :=
  match configuration with
  | .stable voters => hasMajority voters votes
  | .joint oldVoters newVoters => hasMajority oldVoters votes && hasMajority newVoters votes

/-- Without a shared voter, each peer contributes at most one vote to the
sum of the two counts. -/
private theorem disjoint_votes_fit (voters : List UInt64) (a b : UInt64 → Bool)
    (disjoint : ∀ id ∈ voters, ¬ (a id = true ∧ b id = true)) :
    voters.countP a + voters.countP b ≤ voters.length := by
  induction voters with
  | nil => simp
  | cons id tail ih =>
    have rest := ih (fun peer member => disjoint peer (List.mem_cons_of_mem id member))
    have head := disjoint id (by simp)
    cases av : a id <;> cases bv : b id <;> simp [av, bv] at head ⊢ <;> omega

/-- Two strict majorities sum to more than the voter count. They must
share a voter by `disjoint_votes_fit`. -/
theorem majorities_intersect (voters : List UInt64) (a b : UInt64 → Bool)
    (first : hasMajority voters a = true) (second : hasMajority voters b = true) :
    ∃ id ∈ voters, a id = true ∧ b id = true := by
  apply Classical.byContradiction
  intro absent
  have fits := disjoint_votes_fit voters a b (fun id member both => absent ⟨id, member, both⟩)
  simp [hasMajority] at first second
  omega

/-- Entering joint consensus preserves intersection on the old voter list. -/
theorem old_quorum_intersects_joint (oldVoters newVoters : List UInt64) (a b : UInt64 → Bool)
    (old : hasQuorum (.stable oldVoters) a = true)
    (joint : hasQuorum (.joint oldVoters newVoters) b = true) :
    ∃ id ∈ oldVoters, a id = true ∧ b id = true := by
  exact majorities_intersect oldVoters a b old (Bool.and_eq_true_iff.mp joint).1

/-- Leaving joint consensus preserves intersection on the new voter list. -/
theorem joint_quorum_intersects_new (oldVoters newVoters : List UInt64) (a b : UInt64 → Bool)
    (joint : hasQuorum (.joint oldVoters newVoters) a = true)
    (new : hasQuorum (.stable newVoters) b = true) :
    ∃ id ∈ newVoters, a id = true ∧ b id = true := by
  exact majorities_intersect newVoters a b (Bool.and_eq_true_iff.mp joint).2 new

example : hasQuorum (.joint [1, 2, 3] [3, 4, 5]) ([1, 2].contains ·) = false := by decide
example : hasQuorum (.joint [1, 2, 3] [3, 4, 5]) ([3, 4].contains ·) = false := by decide
example : hasQuorum (.joint [1, 2, 3] [3, 4, 5]) ([1, 3, 4].contains ·) = true := by decide

end QuorumKit
