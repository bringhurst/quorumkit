import QuorumKit.Placement.Repair

/-!
# Can two plans start the same spare?

Look up the holder after the first reservation. A second plan can look
up the same slot after a crash. It still has to match the entire plan,
including the original term and configuration index.
-/

namespace QuorumKit.Placement.History

variable {slot : Slot} {plan : Plan} {journal : Journal} {current : View}
  {learner : Option Learner} {committed : Nat} {action : Action}

theorem held (reserved : slot.owner = some plan) (other : Plan) : slot.reserve other = slot := by
  simp [Slot.reserve, reserved]

theorem reviewed (step : journal.review slot current learner committed = some action) :
    slot.owner = some journal.plan ∧ slot.spare = journal.plan.spare ∧ journal.plan.approved ∧
      (some current = (journal.plan.original :: journal.plan.changes)[journal.progress]? ∨
       some current = journal.plan.changes[journal.progress]? ∨ journal.finishedChange current) := by
  simp only [Journal.review] at step
  split at step
  · contradiction
  · rename_i checked
    exact Decidable.not_not.mp checked

theorem one_plan {other : Journal} {second : View} {disk : Option Learner}
    {position : Nat} {work : Action}
    (first : journal.review slot current learner committed = some action)
    (next : other.review slot second disk position = some work) : journal.plan = other.plan :=
  Option.some.inj ((reviewed first).1.symm.trans (reviewed next).1)

/-- Check the two voter counts separately. A zone outage can remove
more than one host from either side of the joint configuration. -/
theorem joint {view : View} {loss : Outage} {joining : List Store}
    (approved : plan.approved) (listed : view ∈ plan.original :: plan.changes)
    (required : loss ∈ plan.budget) (both : view.joining = some joining) :
    view.voters.length < 2 * view.voters.countP loss.up ∧
    joining.length < 2 * joining.countP loss.up := by
  simp only [Plan.approved, Bool.and_eq_true] at approved
  have checked := approved.2
  have margin := List.all_eq_true.mp (List.all_eq_true.mp checked view listed) loss
    (List.mem_cons_of_mem _ required)
  simpa [View.survives, both, Outage.quorum] using margin

/-- The planner can issue a change only at the approved version after
D has applied the committed prefix. A lost reply calls for a journal save. -/
theorem change {expected proposed : View}
    (step : journal.review slot current learner committed = some (.change expected proposed)) :
    expected = current ∧
    some current = (journal.plan.original :: journal.plan.changes)[journal.progress]? ∧
    journal.plan.changes[journal.progress]? = some proposed ∧ current.joining = none ∧
    ∃ disk, learner = some disk ∧ disk.matchesPlan journal.plan ∧ committed ≤ disk.applied := by
  have fresh := (reviewed step).2.2.2
  simp only [Journal.review] at step
  split at step <;> try contradiction
  repeat' first | contradiction | split at step
  all_goals simp_all

/-- Losing both replies can advance the journal by two entries. The
planner must find the exact final view of that one joint change. -/
theorem recovered {updated : Journal}
    (step : journal.review slot current learner committed = some (.record updated)) :
    updated.plan = journal.plan ∧
    (updated.progress = journal.progress + 1 ∨
      updated.progress = journal.progress + 2 ∧ journal.finishedChange current) ∧
    (updated.plan.original :: updated.plan.changes)[updated.progress]? = some current := by
  simp only [Journal.review] at step
  repeat' first | contradiction | split at step
  all_goals simp only [Option.some.injEq, Action.record.injEq, reduceCtorEq] at step
  all_goals subst updated
  all_goals simp_all [Journal.finishedChange]

/-- Only the last entry permits retirement. Save any lost receipt first. -/
theorem retire (step : journal.review slot current learner committed = some .retire) :
    some current = (journal.plan.original :: journal.plan.changes)[journal.progress]? ∧
    journal.progress = journal.plan.changes.length := by
  have fresh := (reviewed step).2.2.2
  have finished : journal.plan.changes[journal.progress]? = none := by
    simp only [Journal.review] at step
    repeat' first | contradiction | split at step
    all_goals simp_all

  have noJoint : journal.finishedChange current = false := by
    simp [Journal.finishedChange, finished]
  rw [finished, noJoint] at fresh
  have atLast := fresh.resolve_right (by simp)
  have lower := List.getElem?_eq_none_iff.mp finished
  have upper := List.getElem?_eq_some_iff.mp atLast.symm
  simp only [List.length_cons] at upper
  obtain ⟨within, _⟩ := upper
  exact ⟨atLast, by omega⟩

end QuorumKit.Placement.History
