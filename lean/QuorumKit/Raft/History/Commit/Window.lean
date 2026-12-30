import QuorumKit.Raft.Native

/-!
# How much of the log does a commit decision need?

Suppose index 7 committed and the leader inherited 512 more entries.
Even a quorum through 519 cannot commit them directly. Index 520 is the
first place to check. See Figure 8 in the Raft paper, §5.4.2.

Prove that term order gives exactly this search interval. Then show that
bisection finds the same index as the full scan for any match table and
both stable and joint voter lists. Each call uses the current suffix, so
replacing a suffix needs no facts about the previous call.
-/

namespace QuorumKit.Raft.History

/-- If `target` is the last match in the interval, each probe keeps it
inside the next interval. The lower endpoint stands for no progress. -/
private theorem search (configuration : Configuration) (matched : UInt64 → Nat) (target lower upper : Nat)
    (left : lower ≤ target) (right : target ≤ upper)
    (cut : ∀ i, lower < i → i ≤ upper → (replicated configuration matched i = true ↔ i ≤ target)) :
    quorumTip configuration matched lower upper = target := by
  induction lower, upper using quorumTip.induct configuration matched with
  | case1 lo hi more probe yes ih =>
    -- The upper midpoint lies strictly above lo. A match keeps it as
    -- the new lower endpoint, including when it is the answer itself.
    have inRange := cut probe (by omega) (by omega)
    rw [quorumTip, ite_eq_left more, ite_eq_left yes]
    exact ih (inRange.mp yes) right fun i h => cut i (by omega)
  | case2 lo hi more probe no ih =>
    -- A miss rules out the probe and all larger indexes.
    have before := mt (cut probe (by omega) (by omega)).mpr no
    rw [quorumTip, ite_eq_left more, ite_eq_right no]
    exact ih left (by omega) fun i h stop => cut i h (by omega)
  | case3 lo hi done =>
    rw [quorumTip, ite_eq_right done]
    omega

/-- In a sorted window ending at or below this term, all the older
entries precede every candidate. The first index is `base + 1`. -/
private theorem current (term : UInt64) (terms : List UInt64) (base i : Nat)
    (sorted : terms.Pairwise (· ≤ ·)) (limit : ∀ t ∈ terms, t ≤ term) :
    (i, term) ∈ (terms.zipIdx (base + 1)).map Prod.swap ↔
      base + terms.countP (· < term) < i ∧ i ≤ base + terms.length := by
  induction terms generalizing base with
  | nil => simp
  | cons t ts ih =>
    obtain ⟨head, tail⟩ := List.pairwise_cons.mp sorted
    have rest := ih (base + 1) tail (fun s mem => limit s (List.mem_cons_of_mem _ mem))

    -- Split membership into the head at base + 1 and the remaining
    -- window. The induction hypothesis uses that slot as its base.
    simp only [List.zipIdx_cons, List.map_cons, Prod.swap_prod_mk, List.mem_cons, Prod.mk.injEq,
      rest, List.length_cons, List.countP_cons]
    by_cases old : t < term
    · -- Removing this older entry moves the start and decreases the
      -- count by one. The first candidate stays in the same slot.
      have different : term ≠ t := fun same => UInt64.not_lt.mpr (same ▸ UInt64.le_refl t) old
      simp only [different, and_false, false_or, decide_eq_true_eq, ite_eq_left old]
      omega
    · -- The head is current. No later term can be smaller.
      have same := UInt64.le_antisymm (limit t (by simp)) (UInt64.not_lt.mp old)
      subst t
      have zero : ts.countP (· < term) = 0 := List.countP_eq_zero.mpr fun s mem =>
        fun h => UInt64.not_lt.mpr (head s mem) (of_decide_eq_true h)
      simp only [zero, decide_eq_true_eq, ite_eq_right old, and_true]
      omega

/-- Only the current-term interval can justify an advance. The full
scan's certificate identifies the last replicated slot in that interval. -/
private theorem scan (configuration : Configuration) (matched : UInt64 → Nat) (term : UInt64)
    (entries : List (Nat × UInt64)) (base lower upper : Nat) (start : base ≤ lower) (stop : lower ≤ upper)
    (window : ∀ i, (i, term) ∈ entries ↔ lower < i ∧ i ≤ upper) :
    let tip := quorumTip configuration matched lower upper
    (if lower < tip then tip else base) = leaderCommit configuration matched term base entries := by
  let chosen := leaderCommit configuration matched term base entries
  have mono : base ≤ chosen := leaderCommit_monotone ..
  have certificate (advance : base < chosen) :=
    leaderCommit_has_certificate configuration matched term base entries advance

  -- An advance has a witness in this window. If none exists, use
  -- `lower` as the search result and leave the caller's commit at base.
  have bound : chosen ≤ upper := by
    by_cases advance : base < chosen
    · exact ((window chosen).mp (certificate advance).1).2
    · omega

  have cut (i : Nat) (lo : lower < i) (hi : i ≤ upper) :
      replicated configuration matched i = true ↔ i ≤ max lower chosen := by
    constructor
    · intro saved
      have covered : i ≤ chosen := leaderCommit_covers_replicated configuration matched term i base entries
        ((window i).mpr ⟨lo, hi⟩) saved
      omega
    · intro covered
      -- The same majorities cover every earlier index, even when the
      -- two sides of a joint configuration use different voters.
      exact replicated_mono configuration matched matched i chosen (by omega) (fun _ => Nat.le_refl _)
        (certificate (by omega)).2

  have found := search configuration matched (max lower chosen) lower upper (by omega) (by omega) cut
  change (if lower < quorumTip configuration matched lower upper then _ else _) = chosen
  rw [found]
  split
  · omega
  · by_cases advance : base < chosen
    · have := ((window chosen).mp (certificate advance).1).1
      omega
    · omega

/-- The C adapter checks order, the term ceiling and the end position.
It counts the older terms while validating that same array. No match or
configuration assumption is needed to replace the full native call. -/
theorem commitWindow_eq (state : ReplicaState) (base older : UInt64) (terms peers indexes : Array UInt64)
    (sorted : terms.toList.Pairwise (· ≤ ·)) (limit : ∀ t ∈ terms.toList, t ≤ state.hard.term)
    (count : older.toNat = terms.toList.countP (· < state.hard.term))
    (last : state.hard.lastLogIndex.toNat = base.toNat + terms.size) :
    Native.commitWindow state base older peers indexes = Native.commit state base terms peers indexes := by
  unfold Native.commitWindow Native.commit commitAsLeader
  cases active : activeMembership state with
  | none => exact UInt64.ofNat_toNat.symm
  | some membership =>
    have size : older.toNat ≤ terms.size := by
      rw [count, ← Array.length_toList]
      exact List.countP_le_length

    have same := scan membership.configuration (Native.commitMatches peers indexes) state.hard.term
      (Native.commitEntries base terms) base.toNat (base.toNat + older.toNat) state.hard.lastLogIndex.toNat
      (by omega) (by omega) (fun i => by
        rw [count, last, ← Array.length_toList]
        exact current state.hard.term terms.toList base.toNat i sorted limit)

    -- Both calls encode the result once. With no advance the encoded
    -- index is the original `base`, including at the last UInt64 slot.
    dsimp only
    rw [← same, apply_ite UInt64.ofNat, UInt64.ofNat_toNat]
    -- Building the lookup table once returns the same match per voter.
    rfl

end QuorumKit.Raft.History
