import QuorumKit.Raft.Capture.Grace

/-!
# Can another lagging voter extend the wait?

The owner keeps the first deferral time for one published base. Every
recheck uses it. Even with an endless stream of new offers the owner
can resume local capture once that first allowance runs out. Publication
still needs a working store and a writer slot.
-/

namespace QuorumKit.Raft.Capture.Grace

variable {limits : Grace} {r : Replay} {why : Trigger} {wake : Nat}

/-- Both limits must hold for the same observation. In particular an
unknown byte count and a zero allowance both rule out deferral. -/
theorem held (wait : limits.hold r why = some wake) :
    (why = .entries ∨ why = .bytes) ∧ r.active ∧ r.first ≤ r.now ∧
    (∃ size, r.bytes = some size ∧ size < limits.logBytes) ∧
    r.now < wake ∧ wake ≤ lastTick ∧ wake ≤ r.first + limits.delayMs ∧
    (∀ tick, r.ageDeadline = some tick → wake ≤ tick) := by
  simp [hold, guard, Option.bind_eq_some_iff] at wait
  obtain ⟨trigger, ⟨active, before⟩, size, known, room, ⟨future, fits⟩, rfl⟩ := wait
  have routine : why = .entries ∨ why = .bytes := by
    by_cases count : why = .entries
    · exact .inl count
    · exact .inr (trigger count)
  refine ⟨routine, active, before, ⟨size, known, room⟩, future, fits, Nat.min_le_left _ _, ?_⟩
  intro tick alarm
  rw [alarm]
  exact Nat.min_le_right _ _

/-- Once either deadline passes, another peer or a smaller log cannot
buy more time. The owner may still need to wait for other resources. -/
theorem expired (late : r.first + limits.delayMs ≤ r.now ∨
    ∃ tick, r.ageDeadline = some tick ∧ tick ≤ r.now) : limits.hold r why = none := by
  cases wait : limits.hold r why with
  | none => rfl
  | some wake =>
    obtain ⟨_, _, _, _, future, _, stop, age⟩ := held wait
    rcases late with passed | ⟨tick, alarm, passed⟩
    · exact absurd future (Nat.not_lt.mpr (Nat.le_trans stop passed))
    · exact absurd future (Nat.not_lt.mpr (Nat.le_trans (age tick alarm) passed))

theorem pressure (limits : Grace) (r : Replay) : limits.hold r .pressure = none := by
  simp [hold, guard]

theorem manual (limits : Grace) (r : Replay) : limits.hold r .manual = none := by
  simp [hold, guard]

end QuorumKit.Raft.Capture.Grace
