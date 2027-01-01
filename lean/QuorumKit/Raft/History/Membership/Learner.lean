import QuorumKit.Raft.History.Membership.Admission

/-!
# Can A charge another fee while D copies the book?

A, B and C are voters. D receives the fee before B and C. Check that
D's answer cannot advance commit. After B answers, A still needs D to
reach the current catch-up target before it starts the joint change.
See Ongaro's thesis, §§4.2.1 and 4.3.

Follow one reservation in one leader term. The host keeps the target
and excludes a second change. It writes each assigned entry before
sending it and cancels the reservation on stepdown or restart.
-/

namespace QuorumKit.Raft.History.MembershipLog

/-- Data entries assigned after admission and before the joint entry.
The host leaves two positions above `limit` for the joint and final lists. -/
inductive DuringCatchup (first : ReplicaState) (limit : UInt64) : ReplicaState → Prop where
  | start : DuringCatchup first limit first
  | fee {before after : ReplicaState} (earlier : DuringCatchup first limit before)
      (assigned : appendLocal before limit = some after) : DuringCatchup first limit after

variable {first state next : ReplicaState} {limit : UInt64}

/-- Data appends change neither the term nor the membership. The new
log tip can move only as far as the last position available for data. -/
theorem DuringCatchup.stable (run : DuringCatchup first limit state)
    (room : first.hard.lastLogIndex ≤ limit) :
    activeMembership state = activeMembership first ∧ state.hard.term = first.hard.term ∧
    first.hard.lastLogIndex ≤ state.hard.lastLogIndex ∧ state.hard.lastLogIndex ≤ limit := by
  induction run with
  | start => exact ⟨rfl, rfl, UInt64.le_refl _, room⟩
  | @fee before after _ assigned ih =>
    obtain ⟨index, _, term, _, _⟩ := appendLocal_extends _ _ _ assigned
    obtain ⟨members, same, grows, _⟩ := ih
    -- A successful assignment checks the preceding index against the
    -- data ceiling. The increment cannot use either reserved position.
    have step : activeMembership after = activeMembership before ∧ before.hard.lastLogIndex < limit := by
      unfold appendLocal at assigned
      split at assigned <;> try contradiction
      split at assigned
      · rename_i fits
        cases assigned
        exact ⟨rfl, fits⟩
      · contradiction
    refine ⟨step.1.trans members, term.trans same, UInt64.le_trans grows ?_, ?_⟩
    · rw [UInt64.le_iff_toNat_le, index]
      exact Nat.le_succ _
    · rw [UInt64.le_iff_toNat_le, index]
      exact UInt64.lt_iff_toNat_lt.mp step.2

private theorem voters_only {voters : List UInt64} {left right : UInt64 → Nat}
    (same : ∀ voter ∈ voters, left voter = right voter) (lower upper : Nat) :
    quorumTip (.stable voters) left lower upper = quorumTip (.stable voters) right lower upper := by
  -- Every probe counts just the old voters. The two searches therefore
  -- take the same branch even when every learner's match differs.
  have probe (i : Nat) : replicated (.stable voters) left i = replicated (.stable voters) right i := by
    have counts : voters.countP (fun v => decide (i ≤ left v)) = voters.countP (fun v => decide (i ≤ right v)) :=
      List.countP_congr fun v member => by rw [same v member]
    simp only [replicated, hasQuorum, Foundation.hasMajority, counts]
  induction lower, upper using quorumTip.induct (.stable voters) left with
  | case1 lo hi more middle yes ih =>
    dsimp only [middle] at yes ih
    unfold quorumTip
    simp only [ite_eq_left more, ← probe, ite_eq_left yes, ih]
  | case2 lo hi more middle no ih =>
    dsimp only [middle] at no ih
    unfold quorumTip
    simp only [ite_eq_left more, ← probe, ite_eq_right no, ih]
  | case3 lo hi done =>
    unfold quorumTip
    simp only [ite_eq_right done]

/-- The compiled commit search ignores matches outside the stable list.
Both match tables use the peer numbers from this election. -/
theorem commit_without_learners {position : Nat} {voters : List UInt64}
    (active : activeMembership state = some ⟨position, .stable voters⟩)
    (base older : UInt64) (a x b y : Array UInt64)
    (same : ∀ voter ∈ voters, Native.commitMatches a x voter = Native.commitMatches b y voter) :
    Native.commitWindow state base older a x = Native.commitWindow state base older b y := by
  simp only [Native.commitWindow, active]
  exact congrArg (fun tip => if base.toNat + older.toNat < tip then tip.toUInt64 else base)
    (voters_only same (base.toNat + older.toNat) state.hard.lastLogIndex.toNat)

/-- Start the change only after the *new* tip commits. The old side
still names exactly the voters the caller approved at admission. -/
theorem DuringCatchup.joint {base index term expected committed ceiling : UInt64}
    {peers : Array UInt64} {target : List UInt64}
    (ready : Native.checkChange first base index false term expected peers = 2)
    (run : DuringCatchup first limit state) (room : first.hard.lastLogIndex ≤ limit)
    (written : appendMembership state committed ceiling (.start target) = some next) :
    committed = state.hard.lastLogIndex ∧ ∃ old, old.Perm peers.toList ∧
      activeMembership next = some ⟨committed.toNat + 1, .joint old target⟩ := by
  have drained := appendMembership_drains_log _ _ _ _ _ written
  obtain ⟨_, _, _, _, _, _, old, active, _, voters⟩ := change_ready.mp ready
  obtain ⟨current, updated, source, after, indexAt, planned⟩ := appendMembership_has_plan _ _ _ _ _ written
  have same := (run.stable room).1.trans active
  cases Option.some.inj (source.symm.trans same)
  rw [← drained] at indexAt
  simp [planMembership, indexAt] at planned
  exact ⟨drained, old, voters, by rw [after, planned.2.2]⟩

end QuorumKit.Raft.History.MembershipLog
