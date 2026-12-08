/-!
# Quorums

A stable configuration has one voter list. A joint configuration checks
both lists independently. See Raft (ATC 2014), §6 and Figure 11.
-/

namespace QuorumKit

inductive Configuration where
  | stable (voters : List UInt64)
  | joint (oldVoters newVoters : List UInt64)
  deriving DecidableEq

/-- Count votes by peer ID. Each voter list must contain distinct IDs. -/
def hasMajority (voters : List UInt64) (votes : UInt64 → Bool) : Bool :=
  decide (voters.length < 2 * voters.countP votes)

/-- A joint configuration needs a majority of each voter list. -/
def hasQuorum (configuration : Configuration) (votes : UInt64 → Bool) : Bool :=
  match configuration with
  | .stable voters => hasMajority voters votes
  | .joint oldVoters newVoters => hasMajority oldVoters votes && hasMajority newVoters votes

private theorem hasMajority_mono (voters : List UInt64) (first second : UInt64 → Bool)
    (extend : ∀ voter, first voter = true → second voter = true)
    (majority : hasMajority voters first = true) : hasMajority voters second = true := by
  have counts : voters.countP first ≤ voters.countP second :=
    List.countP_mono_left fun voter _ vote => extend voter vote
  simp only [hasMajority, decide_eq_true_eq] at majority ⊢
  omega

/-- Additional votes preserve a quorum, including both sides of a joint one. -/
theorem hasQuorum_mono (configuration : Configuration) (first second : UInt64 → Bool)
    (extend : ∀ voter, first voter = true → second voter = true)
    (quorum : hasQuorum configuration first = true) : hasQuorum configuration second = true := by
  cases configuration with
  | stable voters => exact hasMajority_mono voters first second extend quorum
  | joint oldVoters newVoters =>
    obtain ⟨old, new⟩ := Bool.and_eq_true_iff.mp quorum
    exact Bool.and_eq_true_iff.mpr
      ⟨hasMajority_mono oldVoters first second extend old, hasMajority_mono newVoters first second extend new⟩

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

/-- A list whose majority is required by this configuration. -/
def Configuration.HasSide (configuration : Configuration) (voters : List UInt64) : Prop :=
  match configuration with
  | .stable current => voters = current
  | .joint oldVoters newVoters => voters = oldVoters ∨ voters = newVoters

theorem hasMajority_on_side (configuration : Configuration) (voters : List UInt64) (votes : UInt64 → Bool)
    (side : configuration.HasSide voters) (quorum : hasQuorum configuration votes = true) :
    hasMajority voters votes = true := by
  cases configuration with
  | stable current =>
    change voters = current at side
    subst voters
    exact quorum
  | joint oldVoters newVoters =>
    change voters = oldVoters ∨ voters = newVoters at side
    rcases side with rfl | rfl
    · exact (Bool.and_eq_true_iff.mp quorum).1
    · exact (Bool.and_eq_true_iff.mp quorum).2

/-- Quorums whose configurations require a majority of the same list intersect on that list. -/
theorem quorums_intersect_on (first second : Configuration) (voters : List UInt64) (a b : UInt64 → Bool)
    (firstSide : first.HasSide voters) (secondSide : second.HasSide voters)
    (firstQuorum : hasQuorum first a = true) (secondQuorum : hasQuorum second b = true) :
    ∃ id ∈ voters, a id = true ∧ b id = true :=
  majorities_intersect voters a b (hasMajority_on_side first voters a firstSide firstQuorum)
    (hasMajority_on_side second voters b secondSide secondQuorum)

example : hasQuorum (.joint [1, 2, 3] [3, 4, 5]) ([1, 2].contains ·) = false := by decide
example : hasQuorum (.joint [1, 2, 3] [3, 4, 5]) ([3, 4].contains ·) = false := by decide
example : hasQuorum (.joint [1, 2, 3] [3, 4, 5]) ([1, 3, 4].contains ·) = true := by decide

end QuorumKit
