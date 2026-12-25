import QuorumKit.Paxos.Native.Fast

/-!
# What does row zero mean?

B is the first voter to answer. B has voted for the empty string.
Row zero must give the host an empty command. Only a free invitation
can let the customer send any name.
-/

namespace QuorumKit.Paxos.History.Fast

open QuorumKit.Paxos.Fast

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
