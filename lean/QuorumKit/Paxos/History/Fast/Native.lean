import QuorumKit.Paxos.History.Ballot
import QuorumKit.Paxos.History.Mask
import QuorumKit.Paxos.History.Prepare
import QuorumKit.Paxos.Native.Fast

/-!
# What does row zero mean?

B is the first voter to answer. B has voted for the empty string.
Row zero must give the host an empty command. Only a free invitation
can let the customer send any name.
-/

namespace QuorumKit.Paxos.History.Fast

open QuorumKit.Paxos.Fast

/-- A and B each have a pair of columns. Dividing the column by two
locates the coordinator. The low bit tells us which round it asked for. -/
theorem next_round (size peer floor prepares classic fast : UInt64) (direct : Bool)
    (ok : Native.Fast.nextRound size peer floor direct ≠ 0) :
    let q := Native.Fast.rules size prepares classic fast
    let n := Native.Fast.nextRound size peer floor direct
    floor < n ∧ q.owner n = peer ∧ kind n = (if direct then .fast else .classic) := by
  let n := Native.Fast.nextRound size peer floor direct
  let requested : Kind := if direct then .fast else .classic
  obtain ⟨inside, higher, same⟩ := next_column ok
  change (n.toNat - 1) % (2 * size.toNat) = 2 * peer.toNat + (if requested = .fast then 0 else 1) at same

  refine ⟨higher, ?_, ?_⟩
  · have member : peer.toNat < size.toNat := by split at inside <;> omega
    have index : (n.toNat - 1) / 2 % size.toNat = peer.toNat := by
      rw [← Nat.mod_mul_right_div_self, same]
      split <;> omega

    change (Native.Fast.rules size prepares classic fast).owner n = peer
    simp [Quorums.owner, Native.Fast.rules, index, List.getElem?_range member]
  · have parity := congrArg (· % 2) same
    rw [Nat.mod_mul_right_mod] at parity
    have high : floor.toNat < n.toNat := higher
    change kind n = requested
    have odd : (n % 2 == 1) = true ↔ requested = .fast := by
      rw [beq_iff_eq, ← UInt64.toNat_inj, UInt64.toNat_mod]
      change n.toNat % 2 = 1 ↔ requested = .fast
      cases choice : requested <;> simp [choice] at parity ⊢ <;> omega

    simp only [kind, odd]
    cases requested <;> rfl

/-- Both kinds of round collect the same number of promises. A full
set of valid replies passes the first check in `Quorums.recover`.
The fast quorum still decides which names could have won. -/
theorem prepared {α : Type} {size prepares classic fast round : UInt64} {rows : List (Promise α)}
    (valid : (Native.Fast.rules size prepares classic fast).valid = true)
    (batch : Promise.validBatch (Native.group size prepares classic).peers round rows = true)
    (full : Native.prepareFull size prepares classic rows.length.toUInt64 = true) :
    (Native.Fast.rules size prepares classic fast).prepared round rows = true := by
  have counts : (Native.group size prepares classic).valid = true := (Bool.and_eq_true_iff.mp valid).1
  obtain ⟨_, distinct, checked⟩ := valid_batch_iff.mp batch
  have members : rows.map Promise.peer ⊆ (Native.group size prepares classic).peers := by
    intro peer member
    obtain ⟨row, present, rfl⟩ := List.mem_map.mp member
    exact (checked row present).2.1

  have enough := prepare_full_iff counts distinct members
  rw [List.length_map] at enough
  apply Bool.and_eq_true_iff.mpr
  refine ⟨Bool.and_eq_true_iff.mpr ⟨valid, batch⟩, decide_eq_true ?_⟩
  change prepares.toNat ≤ (Native.group size prepares classic).count (rows.map Promise.peer)
  rw [count_rows counts distinct members, List.length_map, enough.mp full]
  exact Nat.le_refl _

/-- In a split round the host builds one mask per command. Once it
has matched the votes, the learner needs just the mask and round. -/
theorem learned_mask {α : Type} [DecidableEq α] {size prepares classic fast : UInt64}
    {proposal : Vote α} {answers : List (Peer × Vote α)} (small : size.toNat ≤ 64)
    (members : supporters proposal answers ⊆ (Native.Fast.rules size prepares classic fast).classic.peers) :
    let q := Native.Fast.rules size prepares classic fast
    Native.Fast.learned q proposal.ballot (replyMask (supporters proposal answers)) =
      q.learned proposal answers := by
  have matching (peers : List Peer) (v : Vote Unit) : supporters v (peers.map (·, v)) = peers := by
    simp [supporters, List.filterMap_map, Function.comp_def]

  simp only [Native.Fast.learned, Quorums.learned, matching, count_mask (roster_fits small) members]

/-- Model the C caller's lookup. The row number indexes the array in
arrival order. It need not be the peer's number. -/
def command (replies : List (Promise ByteArray)) (fresh : Option ByteArray) (row : UInt64) :
    Option (Permission ByteArray) :=
  let i := row.toNat
  if i = 65 then some .free
  else if i = 64 then fresh.map Permission.only
  else if i < 64 then
    ((replies[i]?.bind Promise.accepted).map Vote.value).map Permission.only
  else none

/-- After checking the reply count, the host can borrow a command
from the input table. Successful lookups give the exact invitation. -/
theorem invite_command (q : Quorums) (owner round : UInt64) (answers : Array (Promise ByteArray))
    (fresh : Option ByteArray) (small : answers.size ≤ 64)
    (ok : Native.Fast.invite q owner round answers fresh ≤ 65) :
    command answers.toList fresh (Native.Fast.invite q owner round answers fresh) =
      q.invite owner round answers.toList fresh := by
  unfold Native.Fast.invite Native.Fast.source at ok ⊢
  cases result : q.invite owner round answers.toList fresh with
  | none => simp [result] at ok
  | some m =>
    cases m with
    | free => rfl
    | only name =>
      by_cases same : fresh = some name
      · simp [same, command]
      simp only [result, same, ↓reduceIte] at ok ⊢
      split at ok
      · rename_i i found
        obtain ⟨inside, matchRow, _⟩ := List.findIdx?_eq_some_iff_getElem.mp found
        have fits : i < 64 := Nat.lt_of_lt_of_le inside (by simpa using small)
        have number := UInt64.toNat_ofNat_of_lt' (Nat.lt_trans fits (by decide : 64 < UInt64.size))
        simp only [command, number, show i ≠ 65 by omega, show i ≠ 64 by omega, fits,
          ↓reduceIte, List.getElem?_eq_getElem inside]
        exact congrArg (Option.map Permission.only) (of_decide_eq_true matchRow)
      · contradiction

end QuorumKit.Paxos.History.Fast
