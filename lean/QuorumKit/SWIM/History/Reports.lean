import QuorumKit.SWIM.Reports

/-!
# What can an old alarm change after C answers?

Follow one row through local probes, gossip and suspicion timers.
The row can only move forward. Two observers that hear the same news
can learn it at different times. Compare the reports alone.
-/

namespace QuorumKit.SWIM.History

section
variable {v : View} {now : Nat} {news : Report} {token : Alarm}

/-- Each change needs a later incarnation or a stronger report about
this incarnation. Even a duplicate leaves the local timestamp alone. -/
theorem merge_changed : v.merge now news ≠ v ↔
    v.observedAt ≤ now ∧ news.subject = v.report.subject ∧
    (v.report.incarnation < news.incarnation ∨
      (v.report.incarnation = news.incarnation ∧ v.report.state.rank < news.state.rank)) := by
  simp only [View.merge, Report.supersedes, decide_eq_true_eq]
  split
  · rename_i newer
    refine iff_of_true ?_ newer
    intro same
    have eq : news = v.report := congrArg View.report same
    simp [eq] at newer
  · simp_all

/-- A false suspicion can end at C even after another peer marked C dead.
Copies of that rumor cannot make C advance twice. -/
theorem refuted {c : Owner} (changed : c.refute news ≠ c) :
    c.left = false ∧ news.subject = c.node ∧ news.incarnation = c.incarnation ∧
    (news.state = .suspect ∨ news.state = .dead) ∧
    (c.refute news).report = ⟨c.node, c.incarnation + 1, .alive⟩ ∧
    (c.refute news).refute news = c.refute news := by
  unfold Owner.refute at changed ⊢
  split at changed
  · rename_i current
    obtain ⟨active, self, same, reason⟩ := current
    simp [Owner.report, active, self, same, reason]
  · contradiction

/-- C cannot refute a suspicion after it leaves. -/
theorem left (c : Owner) (news : Report) : c.leave.refute news = c.leave := by
  simp [Owner.leave, Owner.refute]

/-- Only a miss against the same live row can start a local suspicion. -/
theorem suspected {sampled : Nat} {result : Observation}
    (changed : v.observe sampled result ≠ v) :
    result.outcome = .missed ∧ result.probe.observer = v.observer ∧
    result.probe.subject = v.report.subject ∧ sampled = v.report.incarnation ∧
    v.report.state = .alive ∧ (v.observe sampled result).alarm =
      some ⟨v.observer, v.report.subject, sampled, result.observedAt + v.grace⟩ := by
  unfold View.observe at changed ⊢
  split at changed
  · rename_i matchProbe
    obtain ⟨observer, rfl, missed⟩ := matchProbe
    obtain ⟨time, subject, stronger⟩ := merge_changed.mp changed
    simp only at subject stronger
    have alive : v.report.state = .alive := by
      revert stronger
      cases v.report.state <;> simp [Health.rank]

    simp [View.merge, View.alarm, Report.supersedes, Health.rank, observer, missed,
      subject, time, alive]
  · contradiction

/-- Expiration requires the current suspicion and its whole grace period. -/
theorem expires : v.expire now token ≠ v ↔ v.report.state = .suspect ∧
    token = ⟨v.observer, v.report.subject, v.report.incarnation, v.observedAt + v.grace⟩ ∧
    token.due ≤ now := by
  by_cases suspect : v.report.state = .suspect
  · simp only [View.expire, View.alarm, suspect, ite_true, Option.some.injEq]
    split
    · rename_i ready
      obtain ⟨rfl, due⟩ := ready
      have elapsed : v.observedAt ≤ now := Nat.le_trans (Nat.le_add_right _ _) due
      simp [merge_changed, elapsed, suspect, Health.rank, due]
    · simp_all [eq_comm]
  · simp [View.expire, View.alarm, suspect]

/-- Local time can change which alarm fires. For two gossip deliveries
alone, swapping the packets preserves the resulting report. -/
theorem merge_order {a b : Report} (ha : a.subject = v.report.subject)
    (hb : b.subject = v.report.subject) {first last : Nat}
    (start : v.observedAt ≤ first) (later : first ≤ last) :
    ((v.merge first a).merge last b).report = ((v.merge first b).merge last a).report := by
  have tie (incarnation : a.incarnation = b.incarnation)
      (rank : a.state.rank = b.state.rank) : a = b := by
    have state : a.state = b.state := by
      revert rank
      cases a.state <;> cases b.state <;> decide
    cases a
    cases b
    simp_all

  -- Compare each packet to the initial row first. The second delivery
  -- competes with the winner of the first comparison.
  simp only [View.merge, Report.supersedes, decide_eq_true_eq, start, ha, hb, true_and]
  repeat' split
  all_goals simp only [ha, hb, later, Nat.le_trans start later, true_and] at *
  all_goals first | rfl | omega | exact tie (by omega) (by omega)

end

/-- Follow one remote row through any sequence of calls. -/
inductive Seen (start : View) : View → Prop where
  | first : Seen start start
  | gossip {v} (prior : Seen start v) (now : Nat) (news : Report) : Seen start (v.merge now news)
  | probe {v} (prior : Seen start v) (sampled : Nat) (result : Observation) :
      Seen start (v.observe sampled result)
  | timer {v} (prior : Seen start v) (now : Nat) (token : Alarm) : Seen start (v.expire now token)

variable {start v : View} {now : Nat} {news : Report} {token : Alarm}

/-- A row keeps its two identities. Time, incarnation and the rank
within one incarnation never go back. -/
def Advances (start v : View) : Prop :=
  start.observer = v.observer ∧ start.report.subject = v.report.subject ∧
  start.observedAt ≤ v.observedAt ∧ start.report.incarnation ≤ v.report.incarnation ∧
  (start.report.incarnation = v.report.incarnation → start.report.state.rank ≤ v.report.state.rank)

theorem Seen.advances (run : Seen start v) : Advances start v := by
  have merge {row : View} (prior : Advances start row) (now : Nat) (news : Report) :
      Advances start (row.merge now news) := by
    unfold View.merge
    split
    · rename_i changed
      simp only [Report.supersedes, decide_eq_true_eq] at changed
      obtain ⟨time, subject, newer⟩ := changed
      obtain ⟨observer, id, clock, inc, rank⟩ := prior

      refine ⟨observer, id.trans subject.symm, Nat.le_trans clock time, ?_, ?_⟩
      all_goals dsimp only <;> omega
    · exact prior

  induction run with
  | first => simp [Advances]
  | gossip _ now news ih => exact merge ih now news
  | probe _ sampled result ih =>
    unfold View.observe
    split
    · exact merge ih _ _
    · exact ih
  | timer _ now token ih =>
    unfold View.expire
    split
    · exact merge ih _ _
    · exact ih

/-- After hearing 8, A can ignore every delayed input for 7. This also
covers a probe still in flight when the answer arrived. -/
theorem Seen.stale (run : Seen start v) {old : Nat} (before : old < start.report.incarnation)
    (result : Observation) (report : news.incarnation = old) (alarm : token.incarnation = old) :
    v.merge now news = v ∧ v.observe old result = v ∧ v.expire now token = v := by
  obtain ⟨_, _, _, inc, _⟩ := run.advances
  have lt := Nat.lt_of_lt_of_le before inc

  refine ⟨?_, ?_, ?_⟩
  · simp [View.merge, Report.supersedes, report, Nat.not_lt_of_ge (Nat.le_of_lt lt),
      Ne.symm (Nat.ne_of_lt lt)]
  · simp [View.observe, Nat.ne_of_lt lt]
  · apply Classical.byContradiction
    intro changed
    obtain ⟨_, rfl, _⟩ := expires.mp changed
    exact (Nat.ne_of_lt lt) alarm.symm

end QuorumKit.SWIM.History
