import QuorumKit.Raft.Configuration

/-!
# Leader commit

A quorum can advance commit by matching an entry from the leader's term.
That advance commits the preceding entries by prefix. See Raft (ATC 2014),
§5.4.2 and Figure 8 for the reason to check the entry's term.
-/

namespace QuorumKit.Raft

/-- The host reports the highest index at which each voter durably matches
the leader's log. A match at a later index includes the earlier prefix. -/
def replicated (configuration : Configuration) (matchIndex : UInt64 → Nat) (index : Nat) : Bool :=
  hasQuorum configuration (fun voter => decide (index ≤ matchIndex voter))

/-- A quorum that matches an index also matches its prefix. Increasing
any voter match index preserves that quorum. -/
theorem replicated_mono (configuration : Configuration) (first second : UInt64 → Nat)
    (earlier later : Nat) (precedes : earlier ≤ later) (grow : ∀ voter, first voter ≤ second voter)
    (quorum : replicated configuration first later = true) :
    replicated configuration second earlier = true := by
  apply hasQuorum_mono configuration _ _ _ quorum
  intro voter matched
  exact decide_eq_true (Nat.le_trans precedes (Nat.le_trans (of_decide_eq_true matched) (grow voter)))

/-- A leader advances commit through an entry from its own term. Entries
before that entry commit with it. The input lists local index and term pairs. -/
def leaderCommit (configuration : Configuration) (matchIndex : UInt64 → Nat) (term : UInt64) :
    Nat → List (Nat × UInt64) → Nat
  | committed, [] => committed
  | committed, (index, entryTerm) :: rest =>
    -- Try Figure 8 here. Counting an old entry directly would let a later leader erase an
    -- entry we called committed.
    if entryTerm = term ∧ replicated configuration matchIndex index = true then
      leaderCommit configuration matchIndex term (max committed index) rest
    else
      leaderCommit configuration matchIndex term committed rest

theorem leaderCommit_monotone (configuration : Configuration) (matchIndex : UInt64 → Nat) (term : UInt64)
    (committed : Nat) (entries : List (Nat × UInt64)) :
    committed ≤ leaderCommit configuration matchIndex term committed entries := by
  induction entries generalizing committed with
  | nil => exact Nat.le_refl _
  | cons entry entries ih =>
    obtain ⟨index, entryTerm⟩ := entry
    unfold leaderCommit
    split
    · exact Nat.le_trans (Nat.le_max_left ..) (ih _)
    · exact ih _

/-- Commit reaches every local entry from the leader's term with a quorum
of matches. The order of the candidate entries does not affect this rule. -/
theorem leaderCommit_covers_replicated (configuration : Configuration) (matchIndex : UInt64 → Nat)
    (term : UInt64) (index committed : Nat) (entries : List (Nat × UInt64))
    (entry : (index, term) ∈ entries) (quorum : replicated configuration matchIndex index = true) :
    index ≤ leaderCommit configuration matchIndex term committed entries := by
  induction entries generalizing committed with
  | nil => simp at entry
  | cons head tail ih =>
    obtain ⟨tip, entryTerm⟩ := head
    rcases List.mem_cons.mp entry with same | member
    · cases same
      rw [leaderCommit, ite_eq_left ⟨rfl, quorum⟩]
      exact Nat.le_trans (Nat.le_max_right ..) (leaderCommit_monotone configuration matchIndex term _ tail)
    · rw [leaderCommit]
      split <;> exact ih _ member

/-- An advance names a local entry from this term and a quorum of matches.
The final index comes from either the entry at hand or the rest of the list. -/
theorem leaderCommit_has_certificate (configuration : Configuration) (matchIndex : UInt64 → Nat) (term : UInt64)
    (committed : Nat) (entries : List (Nat × UInt64))
    (advanced : committed < leaderCommit configuration matchIndex term committed entries) :
    let index := leaderCommit configuration matchIndex term committed entries
    (index, term) ∈ entries ∧ replicated configuration matchIndex index = true := by
  induction entries generalizing committed with
  | nil => simp [leaderCommit] at advanced
  | cons entry entries ih =>
    obtain ⟨index, entryTerm⟩ := entry
    by_cases reaches : entryTerm = term ∧ replicated configuration matchIndex index = true
    · rw [leaderCommit, ite_eq_left reaches] at advanced ⊢

      -- Did a later entry move the index even farther? If so, the tail of the list holds
      -- the evidence we need.
      let next := leaderCommit configuration matchIndex term (max committed index) entries
      by_cases larger : max committed index < next
      · rcases ih (max committed index) larger with ⟨mem, majority⟩
        exact ⟨List.mem_cons_of_mem _ mem, majority⟩
      · -- The remaining entries did not advance commit. Use the entry at hand.
        have same : next = max committed index :=
          Nat.le_antisymm (Nat.le_of_not_gt larger) (leaderCommit_monotone configuration matchIndex term _ entries)
        change committed < next at advanced

        have grows : committed < index := by omega
        have result : next = index := same.trans (Nat.max_eq_right (Nat.le_of_lt grows))
        change (next, term) ∈ (index, entryTerm) :: entries ∧ replicated configuration matchIndex next = true
        rw [result, reaches.1]
        exact ⟨by simp, reaches.2⟩
    · rw [leaderCommit, ite_eq_right reaches] at advanced ⊢
      rcases ih committed advanced with ⟨mem, majority⟩
      exact ⟨List.mem_cons_of_mem _ mem, majority⟩

/-- Under one configuration and term, increasing the durable match indexes
cannot lower the commit index selected from the same log. -/
theorem leaderCommit_mono_matches (configuration : Configuration) (first second : UInt64 → Nat)
    (term : UInt64) (committed : Nat) (entries : List (Nat × UInt64))
    (grow : ∀ voter, first voter ≤ second voter) :
    leaderCommit configuration first term committed entries ≤
      leaderCommit configuration second term committed entries := by
  by_cases advanced : committed < leaderCommit configuration first term committed entries
  · obtain ⟨entry, quorum⟩ := leaderCommit_has_certificate configuration first term committed entries advanced
    exact leaderCommit_covers_replicated configuration second term _ committed entries entry
      (replicated_mono configuration first second _ _ (Nat.le_refl _) grow quorum)
  · exact Nat.le_trans (Nat.le_of_not_gt advanced)
      (leaderCommit_monotone configuration second term committed entries)

/-- Search the current term's entries in `(lower, upper]`. A majority
that saved an entry also saved its prefix. Probe the upper midpoint so
either answer removes at least one candidate. Return `lower` if none pass. -/
def quorumTip (configuration : Configuration) (matched : UInt64 → Nat) (lower upper : Nat) : Nat :=
  if lower < upper then
    let probe := (lower + upper + 1) / 2
    if replicated configuration matched probe then
      quorumTip configuration matched probe upper
    else
      quorumTip configuration matched lower (probe - 1)
  else
    lower
termination_by upper - lower
decreasing_by all_goals omega

private def matchExample (peer : UInt64) : Nat :=
  if peer = 1 then 6 else if peer = 2 then 5 else if peer = 3 then 4 else 0

example : leaderCommit (.stable [1, 2, 3]) matchExample 3 3 [(4, 2), (5, 3), (6, 3)] = 5 := by decide
example : leaderCommit (.stable [1, 2, 3]) matchExample 4 3 [(4, 2), (5, 3), (6, 3)] = 3 := by decide
example : leaderCommit (.joint [1, 2, 3] [2, 3, 4]) matchExample 3 3 [(4, 2), (5, 3), (6, 3)] = 3 := by decide

end QuorumKit.Raft
