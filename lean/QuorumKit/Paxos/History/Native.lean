import QuorumKit.Paxos.Native

/-!
# Can the host look up the command after the vote?

Peer 2 reports Steve at ballot 5. The host sends Lean the ballot and
peer number, keeping Steve in its own table. If Lean returns 2, does the
lookup give us the same proposal as sending all the commands to Lean?
-/

namespace QuorumKit.Paxos.History

variable {α : Type} (command : Peer → α)

private def lookupVote (vote : Vote Peer) : Vote α :=
  ⟨vote.ballot, command vote.value⟩

/-- Each reply uses the command in its own peer's row for this slot. -/
def lookupPromise (reply : Promise Peer) : Promise α :=
  ⟨reply.peer, reply.ballot, reply.accepted.map (lookupVote command)⟩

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
    simp only [propose, lookup, highest_lookup, List.all_map, List.map_map,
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
      highest_lookup, List.all_map, List.map_map, Function.comp_def, lookupPromise]
    simp only [Families.Checked.propose] at issued
    split at issued
    · rename_i enough
      cases Option.some.inj issued
      rw [ite_eq_left enough]
      cases highest (answers.toList.filterMap Promise.accepted) <;> rfl
    · contradiction

end QuorumKit.Paxos.History
