import QuorumKit.Quorum

namespace QuorumKit

structure Membership where
  index : Nat
  configuration : Configuration

inductive MembershipChange where
  | start (newVoters : List UInt64)
  | finish

/-- Plan a configuration entry from the latest configuration in the local log.
The leader waits for it to commit before appending another configuration entry. -/
def planMembership (current : Membership) (committed nextIndex : Nat) (change : MembershipChange) :
    Option Membership :=
  if current.index ≤ committed ∧ committed < nextIndex then
    match current.configuration, change with
    | .stable oldVoters, .start newVoters =>
      if newVoters ≠ [] ∧ newVoters.Nodup then
        some { index := nextIndex, configuration := .joint oldVoters newVoters }
      else
        none
    | .joint _ newVoters, .finish =>
      some { index := nextIndex, configuration := .stable newVoters }
    | _, _ => none
  else
    none

theorem planMembership_waits_for_commit (current next : Membership) (committed nextIndex : Nat)
    (change : MembershipChange) (planned : planMembership current committed nextIndex change = some next) :
    current.index ≤ committed ∧ committed < nextIndex := by
  by_cases ready : current.index ≤ committed ∧ committed < nextIndex
  · exact ready
  · simp [planMembership, ready] at planned

theorem planMembership_quorums_intersect (current next : Membership) (committed nextIndex : Nat)
    (change : MembershipChange) (planned : planMembership current committed nextIndex change = some next)
    (oldVotes newVotes : UInt64 → Bool) (old : hasQuorum current.configuration oldVotes = true)
    (new : hasQuorum next.configuration newVotes = true) :
    ∃ voter, oldVotes voter = true ∧ newVotes voter = true := by
  have ready := planMembership_waits_for_commit current next committed nextIndex change planned
  cases configuration : current.configuration with
  | stable oldVoters =>
    cases change with
    | start newVoters =>
      by_cases valid : newVoters ≠ [] ∧ newVoters.Nodup
      · simp [planMembership, ready, configuration, valid] at planned
        subst next
        rw [configuration] at old
        obtain ⟨voter, _, both⟩ := old_quorum_intersects_joint oldVoters newVoters oldVotes newVotes old new
        exact ⟨voter, both⟩
      · simp [planMembership, ready, configuration, valid] at planned
    | finish => simp [planMembership, ready, configuration] at planned
  | joint oldVoters newVoters =>
    cases change with
    | start _ => simp [planMembership, ready, configuration] at planned
    | finish =>
      simp [planMembership, ready, configuration] at planned
      subst next
      rw [configuration] at old
      obtain ⟨voter, _, both⟩ := joint_quorum_intersects_new oldVoters newVoters oldVotes newVotes old new
      exact ⟨voter, both⟩

private def oldMembership : Membership := { index := 5, configuration := .stable [1, 2, 3] }
private def jointMembership : Membership := { index := 7, configuration := .joint [1, 2, 3] [2, 3, 4] }

example : (planMembership oldMembership 4 7 (.start [2, 3, 4])).isNone = true := by decide
example : (planMembership oldMembership 5 7 (.start [2, 2, 4])).isNone = true := by decide
example : (planMembership oldMembership 5 7 (.start [2, 3, 4])).isSome = true := by decide
example : (planMembership jointMembership 6 8 .finish).isNone = true := by decide
example : (planMembership jointMembership 7 8 .finish).isSome = true := by decide

end QuorumKit
