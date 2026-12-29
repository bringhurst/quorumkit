import QuorumKit.Raft.Replica.State

/-!
# Where does the correction go?

A leads in term 8 with six entries. Alice files the correction to Steve.
The new tip is index 7 in term 8. A still owes the host a write and its
followers an append. What if the host can store only six entries?
Follow `maxIndex`.

See the [Raft paper](https://raft.github.io/raft.pdf), §5.3.
-/

namespace QuorumKit.Raft

/-- Assign the next log position in the leader's term. The host must finish
writing this entry before using the new position in a replication request. -/
def appendLocal (state : ReplicaState) (maxIndex : UInt64) : Option ReplicaState :=
  match state.role with
  | .leader .. =>
    if state.hard.lastLogIndex < maxIndex then
      let hard := { state.hard with
        lastLogIndex := state.hard.lastLogIndex + 1
        lastLogTerm := state.hard.term }
      some { state with hard }
    else
      none
  | _ => none

theorem appendLocal_extends (state next : ReplicaState) (maxIndex : UInt64)
    (appended : appendLocal state maxIndex = some next) :
    next.hard.lastLogIndex.toNat = state.hard.lastLogIndex.toNat + 1 ∧
      next.hard.lastLogTerm = state.hard.term ∧ next.hard.term = state.hard.term ∧
      next.hard.votedFor = state.hard.votedFor ∧ next.role = state.role := by
  cases role : state.role with
  | follower => simp [appendLocal, role] at appended
  | candidate _ _ => simp [appendLocal, role] at appended
  | leader _ _ _ =>
    by_cases fits : state.hard.lastLogIndex < maxIndex
    · simp only [appendLocal, role, ite_eq_left fits, Option.some.injEq] at appended
      subst next
      refine ⟨?_, rfl, rfl, rfl, rfl⟩

      -- The index limit keeps the fixed-width addition from wrapping.
      rw [UInt64.toNat_add]
      apply Nat.mod_eq_of_lt
      have below := UInt64.lt_iff_toNat_lt.mp fits
      have limit := maxIndex.toNat_lt
      change state.hard.lastLogIndex.toNat + 1 < 2 ^ 64
      omega
    · simp [appendLocal, role, fits] at appended

end QuorumKit.Raft
