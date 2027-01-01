import QuorumKit.Raft.History.Membership.Learner

/-!
# Does A need B when D has saved the fee?

Reserve a fourth voter at index 5. A assigns two more fees before D
can vote. Keep positions 8 and 9 for the two membership entries.
-/

namespace HistoryTests.LearnerWrites
open QuorumKit.Raft QuorumKit.Raft.History.MembershipLog

private def leader : ReplicaState :=
  { hard := ⟨8, some 1, 8, 5⟩, role := .leader (.stable [1, 2, 3]) ⟨1, 8, [1, 2]⟩ rfl }

private def fee (index : UInt64) := { leader with hard.lastLogIndex := index }
private def target : List UInt64 := [1, 2, 3, 4]
private def peers : Array UInt64 := #[1, 2, 3, 4]

private theorem fees : DuringCatchup leader 7 (fee 7) :=
  .fee (before := fee 6) (.fee .start rfl) rfl

-- D matches the whole suffix. Only B's answer can advance the old
-- majority here. Checking again with D absent gives the same answer.
#guard Native.commitWindow (fee 7) 5 0 peers #[7, 5, 5, 7] == 5
#guard Native.commitWindow (fee 7) 5 0 peers #[7, 6, 5, 7] == 6
#guard Native.commitWindow (fee 7) 5 0 peers #[7, 7, 5, 7] == 7
#guard Native.commitWindow (fee 7) 5 0 #[1, 2, 3] #[7, 7, 5] == 7

example : appendLocal (fee 7) 7 = none := rfl
example : appendMembership (fee 7) 6 9 (.start target) = none := rfl
example : Native.checkChange (fee 7) 7 5 true 8 5 #[1, 2, 3] = 1 := by decide

-- A match through the original tip no longer suffices for promotion.
#guard !membershipCaughtUp (fee 7) target (fun _ => some 5)
#guard membershipCaughtUp (fee 7) target (fun _ => some 7)

private def joint := { fee 8 with leaderMembership := some ⟨8, .joint [1, 2, 3] target⟩ }

example : ∃ old, old.Perm [1, 2, 3] ∧ activeMembership joint = some ⟨8, .joint old target⟩ := by
  have ready : Native.checkChange leader 5 5 false 8 5 #[1, 2, 3] = 2 := by decide
  have written : appendMembership (fee 7) 7 9 (.start target) = some joint := rfl
  exact (fees.joint ready (by decide) written).2

end HistoryTests.LearnerWrites
