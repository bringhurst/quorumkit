import QuorumKit.Foundation.Majority

/-!
# Which voters count?

A and B can elect a leader from [A, B, C]. Now change the voters to
[C, D, E]. Can A and B decide when to switch? Try the three examples
at the end of this file. During the change each decision needs a
majority on each list. C can count on both.

Follow the two changes of configuration in Figure 11 of the
[Raft paper](https://raft.github.io/raft.pdf), §6. The intersection
lemmas below follow those steps in order.
-/

namespace QuorumKit.Raft

inductive Configuration where
  | stable (voters : List UInt64)
  | joint (oldVoters newVoters : List UInt64)
  deriving DecidableEq

/-- A joint configuration needs a majority of each voter list. -/
def hasQuorum (configuration : Configuration) (votes : UInt64 → Bool) : Bool :=
  match configuration with
  | .stable voters => Foundation.hasMajority voters votes
  | .joint oldVoters newVoters => Foundation.hasMajority oldVoters votes && Foundation.hasMajority newVoters votes

/-- Could we still form a quorum if we lost up to `losses` more peers?
Try adding D to A, B and C with C offline. The new list needs all three survivors.
Use distinct IDs on each voter list. This check never records a vote. -/
def canLose (configuration : Configuration) (available : UInt64 → Bool) (losses : Nat) : Bool :=
  let enough := fun (voters : List UInt64) => decide (voters.length < 2 * (voters.countP available - losses))

  match configuration with
  | .stable voters => enough voters
  | .joint oldVoters newVoters => enough oldVoters && enough newVoters

/-- Additional votes preserve a quorum, including both sides of a joint one. -/
theorem hasQuorum_mono (configuration : Configuration) (first second : UInt64 → Bool)
    (extend : ∀ voter, first voter = true → second voter = true)
    (quorum : hasQuorum configuration first = true) : hasQuorum configuration second = true := by
  cases configuration with
  | stable voters => exact Foundation.hasMajority_mono voters first second extend quorum
  | joint oldVoters newVoters =>
    -- A joint decision gives us two counts. Grow each count on its own voter list.
    obtain ⟨old, new⟩ := Bool.and_eq_true_iff.mp quorum
    exact Bool.and_eq_true_iff.mpr
      ⟨Foundation.hasMajority_mono oldVoters first second extend old,
        Foundation.hasMajority_mono newVoters first second extend new⟩

/-- Entering joint consensus preserves intersection on the old voter list. -/
theorem old_quorum_intersects_joint (oldVoters newVoters : List UInt64) (a b : UInt64 → Bool)
    (old : hasQuorum (.stable oldVoters) a = true)
    (joint : hasQuorum (.joint oldVoters newVoters) b = true) :
    ∃ id ∈ oldVoters, a id = true ∧ b id = true := by
  exact Foundation.majorities_intersect oldVoters a b old (Bool.and_eq_true_iff.mp joint).1

/-- Leaving joint consensus preserves intersection on the new voter list. -/
theorem joint_quorum_intersects_new (oldVoters newVoters : List UInt64) (a b : UInt64 → Bool)
    (joint : hasQuorum (.joint oldVoters newVoters) a = true)
    (new : hasQuorum (.stable newVoters) b = true) :
    ∃ id ∈ newVoters, a id = true ∧ b id = true := by
  exact Foundation.majorities_intersect newVoters a b (Bool.and_eq_true_iff.mp joint).2 new

/-- A list whose majority is required by this configuration. -/
def Configuration.HasSide (configuration : Configuration) (voters : List UInt64) : Prop :=
  match configuration with
  | .stable current => voters = current
  | .joint oldVoters newVoters => voters = oldVoters ∨ voters = newVoters

theorem hasMajority_on_side (configuration : Configuration) (voters : List UInt64) (votes : UInt64 → Bool)
    (side : configuration.HasSide voters) (quorum : hasQuorum configuration votes = true) :
    Foundation.hasMajority voters votes = true := by
  cases configuration with
  | stable current =>
    change voters = current at side
    subst voters
    exact quorum
  | joint oldVoters newVoters =>
    change voters = oldVoters ∨ voters = newVoters at side

    -- The shared list may occur on either side of this joint configuration.
    rcases side with rfl | rfl
    · exact (Bool.and_eq_true_iff.mp quorum).1
    · exact (Bool.and_eq_true_iff.mp quorum).2

/-- Quorums whose configurations require a majority of the same list intersect on that list. -/
theorem quorums_intersect_on (first second : Configuration) (voters : List UInt64) (a b : UInt64 → Bool)
    (firstSide : first.HasSide voters) (secondSide : second.HasSide voters)
    (firstQuorum : hasQuorum first a = true) (secondQuorum : hasQuorum second b = true) :
    ∃ id ∈ voters, a id = true ∧ b id = true :=
  Foundation.majorities_intersect voters a b (hasMajority_on_side first voters a firstSide firstQuorum)
    (hasMajority_on_side second voters b secondSide secondQuorum)

example : hasQuorum (.joint [1, 2, 3] [3, 4, 5]) ([1, 2].contains ·) = false := by decide
example : hasQuorum (.joint [1, 2, 3] [3, 4, 5]) ([3, 4].contains ·) = false := by decide
example : hasQuorum (.joint [1, 2, 3] [3, 4, 5]) ([1, 3, 4].contains ·) = true := by decide

end QuorumKit.Raft
