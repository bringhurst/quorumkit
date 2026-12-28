import QuorumKit.SWIM.History

/-!
# Can an old report put C back on the suspect list?

C heard about the suspicion at incarnation 7. Try the same rumor
after C answers with 8. Deliver the original alarm during the next
suspicion, with the same due time.
-/

namespace HistoryTests.SWIMReports
open QuorumKit.SWIM

private def c : Owner := ⟨3, 7, false⟩
private def known : View := ⟨1, c.report, 5, 20⟩
private def suspect : Report := ⟨3, 7, .suspect⟩
private def dead : Report := ⟨3, 7, .dead⟩
private def waiting : View := ⟨1, suspect, 10, 20⟩
private def alarm : Alarm := ⟨1, 3, 7, 30⟩
private def missed : Observation := ⟨⟨1, 2, 4, 3⟩, 0, 10, 10, .missed⟩

#guard (Owner.join 3).report = ⟨3, 0, .alive⟩
#guard View.watch 1 5 20 c.report = some known
#guard View.watch 3 5 20 c.report = none
#guard View.watch 1 5 0 c.report = none
#guard View.watch 1 10 20 suspect = some waiting
#guard known.alarm = none

-- Local and relayed suspicions start the same timer. A duplicate leaves it alone.
#guard known.observe 7 missed = waiting
#guard known.merge 10 suspect = waiting
#guard waiting.alarm = some alarm
#guard waiting.merge 29 suspect = waiting
#guard waiting.observe 7 { missed with observedAt := 29 } = waiting
#guard (known.observe 7 { missed with observedAt := 90 }).alarm = some { alarm with due := 110 }
#guard waiting.merge 29 c.report = waiting
#guard waiting.observe 7 { missed with outcome := .answered (some 2) } = waiting
#guard known.observe 7 { missed with outcome := .answered none } = known
#guard known.observe 7 { missed with probe.observer := 2 } = known
#guard known.observe 7 { missed with probe.subject := 4 } = known
#guard known.observe 8 missed = known
#guard known.merge 4 suspect = known
#guard known.merge 10 ⟨4, 8, .dead⟩ = known

-- Firing an alarm needs the whole token and the local time.
#guard waiting.expire 29 alarm = waiting
#guard [{ alarm with observer := 2 }, { alarm with subject := 4 },
    { alarm with incarnation := 6 }, { alarm with due := 29 }].all fun other =>
  waiting.expire 50 other == waiting

private def lost : View := ⟨1, dead, 50, 20⟩
#guard waiting.expire 50 alarm = lost
#guard lost.alarm = none
#guard lost.expire 51 alarm = lost
#guard lost.merge 52 suspect = lost
#guard lost.merge 52 c.report = lost
#guard known.merge 50 dead = lost

-- B hears the rumor five milliseconds later. A's alarm cannot expire B's row.
private def atB := { waiting with observer := 2, observedAt := 15 }
#guard View.watch 2 15 20 waiting.report = some atB
#guard atB.alarm = some ⟨2, 3, 7, 35⟩
#guard (waiting.expire 30 alarm).report = dead
#guard atB.expire 30 alarm = atB
#guard atB.expire 30 ⟨2, 3, 7, 35⟩ = atB
#guard (atB.merge 31 dead).report = dead

-- A miss on 7 cannot suspect 8, even if the new report arrived during the probe.
private def next := c.refute suspect
private def heard : View := ⟨1, ⟨3, 8, .alive⟩, 10, 20⟩
#guard next.report = heard.report
#guard c.refute dead = next
#guard c.refute c.report = c
#guard c.refute ⟨3, 8, .dead⟩ = c
#guard c.refute ⟨4, 7, .suspect⟩ = c
#guard next.refute suspect = next
#guard waiting.merge 10 next.report = heard
#guard heard.observe 7 missed = heard
#guard heard.expire 30 alarm = heard
#guard (lost.merge 51 next.report).report = heard.report

private def again := heard.merge 10 ⟨3, 8, .suspect⟩
#guard again.alarm = some { alarm with incarnation := 8 }
#guard again.expire 30 alarm = again
#guard (again.expire 30 { alarm with incarnation := 8 }).report = ⟨3, 8, .dead⟩
#guard (next.refute again.report).report = ⟨3, 9, .alive⟩

-- The first timer stays harmless through any continuation after the refutation.
example {row : View} (run : History.Seen heard row) (now : Nat) :
    row.expire now alarm = row := by
  have stale := run.stale (now := now) (news := suspect) (token := alarm) (old := 7)
    (by decide) missed rfl rfl
  exact stale.2.2

-- Leave wins a tie. A replacement at C's address has its own identity.
private def gone := c.leave
#guard gone.report = ⟨3, 7, .left⟩
#guard gone.refute suspect = gone
#guard gone.leave = gone
#guard c.refute gone.report = c
#guard (lost.merge 60 gone.report).report = gone.report
#guard (lost.merge 60 gone.report).merge 61 dead = lost.merge 60 gone.report
#guard heard.merge 60 gone.report = heard
#guard (View.watch 1 60 20 gone.report).map (·.merge 61 c.report) =
  some ⟨1, gone.report, 60, 20⟩
#guard (View.watch 1 60 20 gone.report).bind View.alarm = none

private def replacement : View := ⟨1, (Owner.join 4).report, 60, 20⟩
#guard replacement.merge 61 gone.report = replacement
#guard replacement.expire 61 alarm = replacement

end HistoryTests.SWIMReports
