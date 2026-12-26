import QuorumKit.Paxos.History.Steps
import QuorumKit.Paxos.Native

/-!
# Whose turn is it after ballot 5?

A owns 1, 4 and 7. After A hears about 5, the first number it can
use is 7. Asking for a larger one could waste A's last chance. Asking
for 6 could give two cashiers the same number. See Lamport, *Paxos
Made Simple*, §2.5. The host saves its promise before the first send
and includes that promise in the floor after a restart.
-/

namespace QuorumKit.Paxos.History

variable {width column : Nat} {floor b : Ballot}

/-- If A has already used its number in this row, the first number
of the next row is above the floor. -/
private theorem candidate_valid (inside : column < width) (n : Nat) :
    n < Ballot.candidate width column n ∧ (Ballot.candidate width column n - 1) % width = column := by
  have sum := Nat.mod_add_div n width
  have small := Nat.mod_lt n (by omega : 0 < width)
  unfold Ballot.candidate
  dsimp only
  split
  · exact ⟨by omega, by simp [Nat.mod_eq_of_lt inside]⟩
  · refine ⟨by omega, ?_⟩
    rw [Nat.add_right_comm _ 1, Nat.add_sub_cancel, Nat.add_mod_right, Nat.add_mul_mod_self_left]
    exact Nat.mod_eq_of_lt inside

/-- A later ballot in this column is in the current row or a later
one. If the current number is spent, the later ballot must skip it. -/
private theorem candidate_le (above : floor < b) (same : (b.toNat - 1) % width = column) :
    Ballot.candidate width column floor.toNat ≤ b.toNat := by
  have high : floor.toNat < b.toNat := above
  have row : floor.toNat / width ≤ (b.toNat - 1) / width := Nat.div_le_div_right (by omega)
  have sum := Nat.mod_add_div (b.toNat - 1) width
  rw [same] at sum

  unfold Ballot.candidate
  dsimp only
  split
  · have := Nat.mul_le_mul_left width row
    omega
  · have later : floor.toNat / width + 1 ≤ (b.toNat - 1) / width := by
      apply Nat.succ_le_of_lt
      apply Nat.lt_of_le_of_ne row
      intro eq
      rw [← eq] at sum
      omega
    have := Nat.mul_le_mul_left width later
    rw [Nat.mul_succ] at this
    omega

/-- A successful call advances the promise and stays in its column. -/
theorem next_column (ok : Ballot.next width column floor ≠ 0) :
    column < width ∧ floor < Ballot.next width column floor ∧
    ((Ballot.next width column floor).toNat - 1) % width = column := by
  unfold Ballot.next at ok ⊢
  dsimp only at ok ⊢
  split at ok
  · rename_i fits
    rw [ite_eq_left fits, UInt64.lt_iff_toNat_lt, UInt64.toNat_ofNat_of_lt' fits.2]
    exact ⟨fits.1, candidate_valid fits.1 _⟩
  · contradiction

/-- No number gets skipped. If any ballot in this column still fits,
the caller gets one no larger than that ballot. -/
theorem next_le (inside : column < width) (above : floor < b) (same : (b.toNat - 1) % width = column) :
    Ballot.next width column floor ≠ 0 ∧ Ballot.next width column floor ≤ b := by
  have le := candidate_le above same
  have fits := Nat.lt_of_le_of_lt le b.toNat_lt
  have high := (candidate_valid inside floor.toNat).1
  unfold Ballot.next
  dsimp only
  rw [ite_eq_left ⟨inside, fits⟩, UInt64.le_iff_toNat_le, UInt64.toNat_ofNat_of_lt' fits]
  refine ⟨?_, le⟩
  intro zero
  rw [← UInt64.toNat_ofNat_of_lt' fits, zero, UInt64.toNat_zero] at high
  omega

/-- The native sender and the owner used in the agreement proof are
the same peer. Ring Paxos uses the same numbering for its route. -/
theorem next_ballot (group : Configuration) (size peer : UInt64) (members : group.peers.length = size.toNat)
    (ok : Native.nextBallot size peer floor ≠ 0) :
    let n := Native.nextBallot size peer floor
    floor < n ∧ Native.ballotOwner size n = peer ∧ State.owner group n = peer := by
  obtain ⟨_, higher, same⟩ := next_column ok
  refine ⟨higher, ?_, ?_⟩ <;>
    simp only [Native.ballotOwner, State.owner, members, Ballot.owner, Native.nextBallot, same, UInt64.ofNat_toNat]

/-- A starts with the promise it read from disk. The floor can also
include a refusal from B. Saving the result lets A start waiting for
replies in the step model. The host sends only after that save. -/
theorem next_promise {α : Type} [DecidableEq α] (state : State α) (size peer prepares accepts : UInt64)
    (saved : (state.logs peer).disk.promised ≤ floor) (ok : Native.nextBallot size peer floor ≠ 0) :
    let group := Native.group size prepares accepts
    let n := Native.nextBallot size peer floor
    let disk := (state.logs peer).disk
    Step group state (state.promise group peer n { disk with promised := n }) := by
  let group := Native.group size prepares accepts
  obtain ⟨higher, _, owner⟩ := next_ballot group size peer (by simp [group, Native.group]) ok
  have member : peer ∈ group.peers := by
    exact List.mem_map.mpr ⟨peer.toNat, List.mem_range.mpr (next_column ok).1, UInt64.ofNat_toNat⟩

  apply Step.promise _ _ _ member (.inl owner.symm)
  simp [Acceptor.prepare, UInt64.lt_of_le_of_lt saved higher]

end QuorumKit.Paxos.History
