import QuorumKit.Paxos.History.Journal
import QuorumKit.Paxos.Native

/-!
# Can the host look up the command after the vote?

Peer 2 reports Steve at ballot 5. The host sends Lean the ballot and
peer number, keeping Steve in its own table. If Lean returns 2, does the
lookup give us the same proposal as sending all the commands to Lean?
-/

namespace QuorumKit.Paxos.History

/-- The host keeps the bytes. Two ballots and one entry comparison tell
Lean whether the vote in this slot is exactly the incoming vote. -/
private theorem same_vote {α : Type} [DecidableEq α] (old : Option (Vote α)) (v : Vote α) :
    (decide ((old.map Vote.ballot).getD 0 = v.ballot) && decide (old.map Vote.value = some v.value)) =
      decide (old = some v) := by
  cases old with
  | none => simp
  | some w =>
    cases w
    cases v
    simp

/-- Does the native reply need a new save? Check the host's window and
promise floor. Within those limits use the complete disk as the reference:
`Compact.accept` must succeed and `Journal.vote` names the exact change. -/
theorem check_vote {α σ : Type} [DecidableEq α] (disk : Compact α σ) (cut slot : UInt64)
    (atCut : disk.checkpoint.cut = cut.toNat) (v : Vote α) :
    let s := slot.toNat
    let old := disk.suffix.accepted s
    let previous := (old.map Vote.ballot).getD 0
    let same := decide (old.map Vote.value = some v.value)
    Native.checkVote cut slot disk.suffix.promised previous v.ballot same =
      Native.actionCode (if s > disk.checkpoint.cut + 65536 ∨ s ≥ 2^63 ∨ previous > disk.suffix.promised
        then .refuse
        else match disk.accept s v with
          | none => .refuse
          | some _ => if (Journal.vote disk s v).isEmpty then .reply else .save) := by
  dsimp only [Native.checkVote, Journal.checkVote]
  rw [← atCut, same_vote]
  split
  · rfl
  · by_cases live : disk.checkpoint.cut < slot.toNat
    · simp only [Compact.accept, live, true_and, ↓reduceIte, Acceptor.accept, decide_eq_true_eq]
      split
      · unfold Journal.vote
        split <;> rfl
      · rfl
    · simp [live, Compact.accept]

/-- The host writes the three numbers returned by `planSave`. No field
loses high bits on its way through the native call. -/
theorem plan_save (base sequence bytes size : UInt64) {next : Journal.Cursor}
    (ok : Journal.Cursor.plan ⟨base.toNat, sequence.toNat, bytes.toNat⟩ size.toNat = some next) :
    (Native.planSave base sequence bytes size).toList.map UInt64.toNat = [next.base, next.sequence, next.bytes] := by
  have valid := (Journal.Cursor.planned ok).2.1
  simp [Journal.Cursor.valid, Journal.Cursor.maxBytes] at valid

  have small : ∀ n : Nat, n < 2^64 → n.toUInt64.toNat = n := by
    intro n h
    exact Nat.mod_eq_of_lt h

  unfold Native.planSave
  simp only [ok]
  change [next.base.toUInt64.toNat, next.sequence.toUInt64.toNat, next.bytes.toUInt64.toNat] = _
  rw [small next.base (by omega), small next.sequence (by omega), small next.bytes (by omega)]

variable {α : Type} (command : Peer → α)

private def lookupVote (vote : Vote Peer) : Vote α :=
  ⟨vote.ballot, command vote.value⟩

/-- Each reply uses the command in its own peer's row for this slot. -/
def lookupPromise (reply : Promise Peer) : Promise α :=
  ⟨reply.peer, reply.ballot, reply.accepted.map (lookupVote command)⟩

/-- Replacing peer numbers with commands preserves every admission check. -/
private theorem lookup_batch (members : List Peer) (b : Ballot) (rows : List (Promise Peer)) :
    Promise.validBatch members b (rows.map (lookupPromise command)) = Promise.validBatch members b rows := by
  simp only [Promise.validBatch, lookupPromise, lookupVote, List.map_map, Function.comp_def,
    List.all_map, Option.all_map]
  rfl

private theorem lookup_answers (answers : Array (Promise Peer)) :
    (answers.toList.map (lookupPromise command)).filterMap Promise.accepted =
      (answers.toList.filterMap Promise.accepted).map (lookupVote command) := by
  simp [List.filterMap_map, List.map_filterMap, Function.comp_def, lookupPromise]

private theorem highest_lookup (votes : List (Vote Peer)) :
    highest (votes.map (lookupVote command)) = (highest votes).map (lookupVote command) := by
  induction votes with
  | nil => rfl
  | cons head tail ih =>
    simp only [List.map_cons, highest, ih]
    cases highest tail with
    | none => rfl
    | some best =>
      -- Looking up a name leaves the ballot comparison alone, including ties.
      by_cases newer : best.ballot < head.ballot <;> simp [lookupVote, newer]

/-- Row `size` holds the fresh command. The C caller accepts a result at
most `size` and rejects the failure code. On success it can look up just
that row. This holds for every table of commands, including no-ops. -/
theorem select_command (size prepares accepts ballot : UInt64) (answers : Array (Promise Peer))
    (small : size ≤ 64) (success : Native.select size prepares accepts ballot answers ≤ size) :
    propose (Native.group size prepares accepts) ballot (answers.toList.map (lookupPromise command))
      (command size) = some ⟨ballot, command (Native.select size prepares accepts ballot answers)⟩ := by
  have lookup := lookup_answers command answers
  simp only [Native.select] at success ⊢
  cases issued : propose (Native.group size prepares accepts) ballot answers.toList size with
  | none =>
    -- The failure code lies outside every table the C binding accepts.
    rw [issued] at success
    have impossible : ¬ UInt64.ofNat (UInt64.size - 1) ≤ 64 := by decide
    exact (impossible (UInt64.le_trans success small)).elim
  | some vote =>
    -- The two quorums count the same peers. Only the payload changes.
    simp only [propose, lookup, highest_lookup, lookup_batch, List.map_map,
      Function.comp_def, lookupPromise]
    simp only [propose] at issued
    split at issued
    · rename_i enough
      cases Option.some.inj issued
      rw [ite_eq_left enough]
      cases highest (answers.toList.filterMap Promise.accepted) <;> rfl
    · contradiction

/-- The cached intersection check and a peer index give the same
proposal as checking both families with the full commands. -/
theorem select_family_command (policy : Families.Checked) (ballot : UInt64)
    (answers : Array (Promise Peer)) (size : UInt64) (identity : size.toNat = policy.group.size)
    (small : size ≤ 64) (success : Native.Family.select policy ballot answers ≤ size) :
    policy.group.propose ballot (answers.toList.map (lookupPromise command)) (command size) =
      some ⟨ballot, command (Native.Family.select policy ballot answers)⟩ := by
  have lookup := lookup_answers command answers
  simp only [Native.Family.select, ← identity, UInt64.ofNat_toNat] at success ⊢
  cases issued : policy.propose ballot answers.toList size with
  | none =>
    rw [issued] at success
    have impossible : ¬ UInt64.ofNat (UInt64.size - 1) ≤ 64 := by decide
    exact (impossible (UInt64.le_trans success small)).elim
  | some vote =>
    simp only [Families.propose, dite_eq_left policy.valid, Families.Checked.propose, lookup,
      highest_lookup, lookup_batch, List.map_map, Function.comp_def, lookupPromise]
    simp only [Families.Checked.propose] at issued
    split at issued
    · rename_i enough
      cases Option.some.inj issued
      rw [ite_eq_left enough]
      cases highest (answers.toList.filterMap Promise.accepted) <;> rfl
    · contradiction

end QuorumKit.Paxos.History
