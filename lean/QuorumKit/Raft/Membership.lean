import QuorumKit.Raft.Configuration

/-!
# Membership changes

A stable configuration changes to a joint configuration with both voter
lists. Once the joint entry commits, the leader can append the final
configuration. See Raft (ATC 2014), §6, and Ongaro's thesis, §4.3.

Catch up learners before appending the joint entry. This keeps a slow
learner from becoming a voter too early. See Ongaro's thesis, §4.2.1.
The host measures progress and decides when to give up on a slow learner.
-/

namespace QuorumKit.Raft

/-- The latest configuration and the log index that introduced it. -/
structure Membership where
  index : Nat
  configuration : Configuration

inductive MembershipChange where
  | start (newVoters : List UInt64)
  | finish

/-- New voters need a durable match at or beyond the barrier. An existing
voter can lag. A missing match does not count at index zero. -/
def votersCaughtUp (oldVoters newVoters : List UInt64) (barrier : Nat)
    (matchIndex : UInt64 → Option Nat) : Bool :=
  newVoters.all fun voter => oldVoters.contains voter ||
    (matchIndex voter).any (fun index => decide (barrier ≤ index))

theorem votersCaughtUp_has_match (oldVoters newVoters : List UInt64) (barrier : Nat)
    (matchIndex : UInt64 → Option Nat) (ready : votersCaughtUp oldVoters newVoters barrier matchIndex = true)
    (voter : UInt64) (new : voter ∈ newVoters) (added : voter ∉ oldVoters) :
    ∃ index, matchIndex voter = some index ∧ barrier ≤ index := by
  have reaches := List.all_eq_true.mp ready voter new
  cases matched : matchIndex voter with
  | none => simp [added, matched] at reaches
  | some index =>
    simp [added, matched] at reaches
    exact ⟨index, rfl, reaches⟩

/-- Plan a configuration entry from the latest configuration in the local log.
The leader waits for it to commit before appending another configuration entry. -/
def planMembership (current : Membership) (committed nextIndex : Nat) (change : MembershipChange) :
    Option Membership :=
  -- Each change gets its own index. Wait for the preceding configuration to commit before
  -- taking the next step.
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

theorem planMembership_index {current next : Membership} {committed nextIndex : Nat}
    {change : MembershipChange} (planned : planMembership current committed nextIndex change = some next) :
    next.index = nextIndex := by
  unfold planMembership at planned
  split at planned
  · split at planned
    next newVoters _ =>
      split at planned
      · cases planned
        rfl
      · contradiction
    next =>
      cases planned
      rfl
    next => contradiction
  · contradiction

/-- Finishing a change uses the joint entry's new voters. A caller cannot
choose a different voter list at this step. -/
theorem planMembership_finishes_committed_joint (current next : Membership) (committed nextIndex : Nat)
    (planned : planMembership current committed nextIndex .finish = some next) :
    ∃ oldVoters newVoters, current.configuration = .joint oldVoters newVoters ∧
      next.configuration = .stable newVoters ∧ current.index ≤ committed := by
  have ready := planMembership_waits_for_commit current next committed nextIndex .finish planned
  cases configuration : current.configuration with
  | stable _ => simp [planMembership, ready, configuration] at planned
  | joint oldVoters newVoters =>
    simp [planMembership, ready, configuration] at planned
    subst next
    exact ⟨oldVoters, newVoters, rfl, rfl, ready.1⟩

/-- Starting a change still needs the current voters. Finishing a change
still needs the new side of the joint configuration. -/
def Configuration.transitionSide : Configuration → List UInt64
  | .stable voters => voters
  | .joint _ voters => voters

theorem Configuration.has_transition_side (configuration : Configuration) :
    configuration.HasSide configuration.transitionSide := by
  cases configuration
  · rfl
  · exact Or.inr rfl

/-- Every legal plan from the same configuration needs a majority of
this side, including plans proposing different new lists. -/
theorem planMembership_keeps_transition_side (current next : Membership) (committed nextIndex : Nat)
    (change : MembershipChange) (planned : planMembership current committed nextIndex change = some next) :
    next.configuration.HasSide current.configuration.transitionSide := by
  have ready := planMembership_waits_for_commit current next committed nextIndex change planned
  cases configuration : current.configuration with
  | stable oldVoters =>
    cases change with
    | start newVoters =>
      by_cases valid : newVoters ≠ [] ∧ newVoters.Nodup
      · simp [planMembership, ready, configuration, valid] at planned
        subst next
        exact Or.inl rfl
      · simp [planMembership, ready, configuration, valid] at planned
    | finish => simp [planMembership, ready, configuration] at planned
  | joint _ newVoters =>
    cases change with
    | start _ => simp [planMembership, ready, configuration] at planned
    | finish =>
      simp [planMembership, ready, configuration] at planned
      subst next
      rfl

/-- One voter list still needs a majority after either membership step. -/
theorem planMembership_shares_side (current next : Membership) (committed nextIndex : Nat)
    (change : MembershipChange) (planned : planMembership current committed nextIndex change = some next) :
    ∃ voters, current.configuration.HasSide voters ∧ next.configuration.HasSide voters :=
  ⟨current.configuration.transitionSide, current.configuration.has_transition_side,
    planMembership_keeps_transition_side current next committed nextIndex change planned⟩

/-- The two steps share a majority on the side that stays the same. This
compares adjacent configurations, one successful plan at a time. -/
theorem planMembership_quorums_intersect (current next : Membership) (committed nextIndex : Nat)
    (change : MembershipChange) (planned : planMembership current committed nextIndex change = some next)
    (oldVotes newVotes : UInt64 → Bool) (old : hasQuorum current.configuration oldVotes = true)
    (new : hasQuorum next.configuration newVotes = true) :
    ∃ voter, oldVotes voter = true ∧ newVotes voter = true := by
  -- First identify the list both configurations need. Only then can we look for a voter
  -- shared by the two decisions.
  obtain ⟨voters, before, after⟩ := planMembership_shares_side current next committed nextIndex change planned
  obtain ⟨voter, _, votes⟩ := quorums_intersect_on _ _ voters oldVotes newVotes before after old new
  exact ⟨voter, votes⟩

private def oldMembership : Membership := { index := 5, configuration := .stable [1, 2, 3] }
private def jointMembership : Membership := { index := 7, configuration := .joint [1, 2, 3] [2, 3, 4] }

example : (planMembership oldMembership 4 7 (.start [2, 3, 4])).isNone = true := by decide
example : (planMembership oldMembership 5 7 (.start [2, 2, 4])).isNone = true := by decide
example : (planMembership oldMembership 5 7 (.start [2, 3, 4])).isSome = true := by decide
example : (planMembership jointMembership 6 8 .finish).isNone = true := by decide
example : (planMembership jointMembership 7 8 .finish).isSome = true := by decide

end QuorumKit.Raft
