import QuorumKit.SegmentedLog.History.Directory
import QuorumKit.SegmentedLog.Roll

/-!
# Can two coordinators choose different successors?

Start with a committed slot. Project later metadata commits onto the
segment directory. The directory proof fixes both the bytes and the
successor. The slot fixes the operation and the participants.
-/

namespace QuorumKit.SegmentedLog.History

variable {Value : Type} {plan : Plan} {task next : Roll Value} {segment : Segment}

theorem reserved (saved : Roll.reserve segment none plan = some task) :
    segment = plan.source ∧ segment.valid ∧ (segment.successor 0 plan.writer plan.copies).valid ∧
    task = ⟨plan, .closing⟩ := by
  simp [Roll.reserve, Roll.beginRoll] at saved
  obtain ⟨⟨rfl, valid, members⟩, rfl⟩ := saved
  exact ⟨rfl, valid, members, rfl⟩

theorem resumed (saved : Roll.reserve segment (some task) plan = some next) :
    task.plan = plan ∧ task = next := by
  simp [Roll.reserve] at saved
  exact ⟨saved.1.2, saved.2⟩

/-- A fence reply comes from the disk named by the saved assignment.
As in `Run`, only a completed save permits sending that reply. -/
theorem fenced {peer : Nat} {before after : Disk segment peer Value} {report : Report Value}
    (step : task.fence before = some (after, report)) :
    task.entry = .closing ∧ task.plan.source = segment ∧ peer ∈ segment.copies ∧
    after.recover.fenced ∧ report = ⟨segment, peer, after.recover.saved⟩ := by
  unfold Roll.fence at step
  split at step <;> try contradiction
  rename_i work
  have closing : task.entry = .closing := by
    cases entry : task.entry with
    | sealed _ link => cases link <;> simp [Roll.resume, entry] at work
    | active => simp [Roll.resume, entry] at work
    | closing => rfl

  unfold Disk.freeze at step
  split at step <;> simp at step
  rename_i checked
  obtain ⟨rfl, rfl⟩ := step
  exact ⟨closing, checked.1, checked.2.2, rfl, rfl⟩

variable [DecidableEq Value]

/-- Include duplicate requests and stale completions. Only the inbox
changes when a coordinator crashes. Recovery reads the same slot. -/
inductive RollSteps (task : Roll Value) : Roll Value → Prop where
  | now : RollSteps task task
  | publish {prior : Roll Value} (before : RollSteps task prior) (request : Plan)
      (reports : List (Report Value)) : RollSteps task (prior.publish request reports)
  | link {prior : Roll Value} (before : RollSteps task prior) (request : Plan) :
      RollSteps task (prior.link request)

theorem RollSteps.directory (run : RollSteps task next) :
    next.plan = task.plan ∧ Later task.plan.source task.entry next.entry := by
  induction run with
  | now => exact ⟨rfl, .now⟩
  | publish _ request reports ih =>
    unfold Roll.publish
    split
    · refine ⟨ih.1, ?_⟩
      simp only [ih.1]
      exact .step ih.2 request.source (.publish reports)
    · exact ih
  | link _ request ih =>
    unfold Roll.link
    split
    · refine ⟨ih.1, ?_⟩
      simp only [ih.1]
      exact .step ih.2 request.source (.roll request.writer request.copies)
    · exact ih

/-- Once the link commits, even an old coordinator with different
reports and a different roster cannot change any part of the slot. -/
theorem RollSteps.fixed {data : List Value} {successor : Segment} (run : RollSteps task next)
    (linked : task.entry = .sealed data (some successor)) : next = task := by
  obtain ⟨identity, history⟩ := run.directory
  rw [linked] at history
  obtain ⟨_, same, impossible | rfl⟩ := sealed history
  · contradiction
  · cases task
    cases next
    simp_all

/-- Two metadata commits suffice once the coordinator has a consistent
set of reports. This step count assumes the metadata quorum makes progress.
The reports can include just one replica whose fence reached disk. -/
theorem finish_roll {reports : List (Report Value)} {data : List Value}
    (saved : Roll.reserve segment none plan = some task) (ready : choose segment reports = some data) :
    ((task.publish plan reports).link plan).entry =
      .sealed data (some (segment.successor data.length plan.writer plan.copies)) := by
  obtain ⟨rfl, valid, members, rfl⟩ := reserved saved
  have roster : (plan.source.successor data.length plan.writer plan.copies).valid := members
  simp [Roll.publish, Roll.link, Entry.apply, valid, ready, roster]

/-- After publication there are just two possible states, before and
    after committing the link. Repeating the link reaches the same state. -/
private theorem link_after_retries {data : List Value} {successor : Segment} (run : RollSteps task next)
    (closed : task.entry = .sealed data none)
    (final : (task.link task.plan).entry = .sealed data (some successor)) :
    next.link task.plan = task.link task.plan := by
  induction run with
  | now => rfl
  | @publish prior before request reports ih =>
    have history := before.directory.2
    rw [closed] at history
    obtain ⟨last, same, _⟩ := sealed history
    have unchanged : prior.publish request reports = prior := by
      unfold Roll.publish
      split
      · simp [same, Entry.apply]
        rw [← same]
      · rfl
    rwa [unchanged]
  | @link prior before request ih =>
    by_cases current : prior.plan = request
    · have name := before.directory.1
      have equal : request = task.plan := current.symm.trans name
      rw [equal, ih]
      -- Once the link has a successor, the directory rejects a second roll.
      exact RollSteps.fixed (.link .now task.plan) final
    · have unchanged : prior.link request = prior := by simp [Roll.link, current]
      rwa [unchanged]

/-- After the last crash, a live fenced source can report its prefix.
The metadata quorum must process the publication and a later link request.
Retries from any coordinator can run between them and after completion. -/
theorem roll_progress {reports : List (Report Value)} {data : List Value} {state : Nat → Roll Value}
    (saved : Roll.reserve segment none plan = some task) (ready : choose segment reports = some data)
    (ordered : ∀ t k, t ≤ k → RollSteps (state t) (state k))
    (publish : ∃ t, state t = task.publish plan reports)
    (schedule : ∀ t, (state t).resume = some .publishLink → ∃ k ≥ t, state (k + 1) = (state k).link plan) :
    ∃ t, ∀ k ≥ t, (state k).resume = some (.done (segment.successor data.length plan.writer plan.copies)) := by
  obtain ⟨t, published⟩ := publish
  have finish := finish_roll saved ready
  obtain ⟨rfl, valid, _, rfl⟩ := reserved saved
  have waiting : (state t).resume = some .publishLink := by
    simp [published, Roll.resume, Roll.publish, Entry.apply, valid, ready]
  obtain ⟨k, later, linked⟩ := schedule t waiting
  have history := ordered t k later
  rw [published] at history

  -- The quorum can process other requests before the scheduled link.
  -- Reapplying this link gives exactly the two-step result either way.
  have named : ((⟨plan, .closing⟩ : Roll Value).publish plan reports).plan = plan := by simp [Roll.publish]
  have same := link_after_retries (data := data)
    (successor := plan.source.successor data.length plan.writer plan.copies)
    history (by simp [Roll.publish, Entry.apply, valid, ready]) (by
      rw [named]
      exact finish)
  rw [named] at same
  have done : (state (k + 1)).entry = .sealed data
      (some (plan.source.successor data.length plan.writer plan.copies)) := by
    rw [linked, same]
    exact finish

  refine ⟨k + 1, fun n time => ?_⟩
  rw [(ordered _ _ time).fixed done]
  simp [Roll.resume, done]

private theorem RollSteps.trans {middle : Roll Value}
    (before : RollSteps task middle) (after : RollSteps middle next) : RollSteps task next := by
  induction after with
  | now => exact before
  | publish _ request reports ih => exact ih.publish request reports
  | link _ request ih => exact ih.link request

/-- Find the first set of reports that changed the slot. An intervening
link can hide the state just after publication from the next coordinator. -/
private theorem RollSteps.first_seal (run : RollSteps task next)
    (saved : Roll.reserve segment none plan = some task) :
    next = task ∨ ∃ reports data, choose segment reports = some data ∧
      RollSteps (task.publish plan reports) next := by
  induction run with
  | now => exact .inl rfl
  | publish _ request reports prior =>
    rcases prior with rfl | ⟨first, data, ready, later⟩
    · -- Until a publication succeeds, every retry sees the intent.
      by_cases current : request = plan
      · subst request
        cases picked : choose segment reports with
        | some data => exact .inr ⟨reports, data, picked, .now⟩
        | none =>
          obtain ⟨rfl, valid, _, rfl⟩ := reserved saved
          left
          simp [Roll.publish, Entry.apply, valid, picked]
      · have same := (reserved saved).2.2.2
        left
        simp [Roll.publish, same, Ne.symm current]
    · exact .inr ⟨first, data, ready, later.publish request reports⟩
  | link _ request prior =>
    rcases prior with rfl | ⟨first, data, ready, later⟩
    · -- An early link cannot skip the seal.
      obtain ⟨rfl, valid, _, rfl⟩ := reserved saved
      left
      simp [Roll.link, Entry.apply]
    · exact .inr ⟨first, data, ready, later.link request⟩

/-- A coordinator that lost every reply starts with the intent. Let the
metadata service process a valid publication and any link still needed.
An earlier publication can win with a different length. Find its reports
and prove that the resulting successor stays fixed. -/
theorem scheduled_roll {state : Nat → Roll Value}
    (saved : Roll.reserve segment none plan = some task) (start : state 0 = task)
    (ordered : ∀ t k, t ≤ k → RollSteps (state t) (state k))
    (publish : ∃ k reports data, choose segment reports = some data ∧
      state (k + 1) = (state k).publish plan reports)
    (schedule : ∀ t, (state t).resume = some .publishLink → ∃ k ≥ t, state (k + 1) = (state k).link plan) :
    ∃ reports data, choose segment reports = some data ∧
      ∃ t, ∀ k ≥ t, (state k).entry = .sealed data (some (segment.successor data.length plan.writer plan.copies)) := by
  obtain ⟨k, sent, proposed, ready, applied⟩ := publish
  have prior := ordered 0 k (Nat.zero_le k)
  rw [start] at prior

  -- The scheduled command either publishes the seal or runs after a
  -- competing publication. In both cases we have the winning reports.
  have winner : ∃ reports data, choose segment reports = some data ∧
      RollSteps (task.publish plan reports) (state (k + 1)) := by
    rw [applied]
    rcases prior.first_seal saved with waiting | ⟨reports, data, picked, steps⟩
    · rw [waiting]
      exact ⟨sent, proposed, ready, .now⟩
    · exact ⟨reports, data, picked, steps.publish plan sent⟩
  obtain ⟨reports, data, picked, steps⟩ := winner
  refine ⟨reports, data, picked, ?_⟩
  have finish := finish_roll saved picked
  have closed : (task.publish plan reports).entry = .sealed data none := by
    obtain ⟨rfl, valid, _, rfl⟩ := reserved saved
    simp [Roll.publish, Entry.apply, valid, picked]
  have history := steps.directory.2
  rw [closed] at history
  obtain ⟨last, same, _⟩ := sealed history
  have original : (task.publish plan reports).plan = plan := by
    rw [(reserved saved).2.2.2]
    simp [Roll.publish]

  -- Schedule a missing link. If the successor already exists, repeating
  -- the link at the current step leaves that same slot in place.
  have link : ∃ n ≥ k + 1, ∃ t, state t = (state n).link plan := by
    cases last with
    | none =>
      obtain ⟨n, later, done⟩ := schedule (k + 1) (by simp [Roll.resume, same])
      exact ⟨n, later, n + 1, done⟩
    | some successor =>
      exact ⟨k + 1, Nat.le_refl _, k + 1, (RollSteps.fixed (.link .now plan) same).symm⟩
  obtain ⟨n, later, t, linked⟩ := link
  have through := steps.trans (ordered _ _ later)
  have equal := link_after_retries through closed (successor := segment.successor data.length plan.writer plan.copies)
    (by rw [original, finish])
  rw [original] at equal
  have done := congrArg Roll.entry (linked.trans equal)
  rw [finish] at done
  refine ⟨t, fun j time => ?_⟩
  rw [(ordered _ _ time).fixed done, done]

end QuorumKit.SegmentedLog.History
