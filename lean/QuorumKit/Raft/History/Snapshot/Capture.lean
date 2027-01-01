import QuorumKit.Raft.Capture

/-!
# What does a local capture request establish?

The owner has finished applying the sampled prefix and uses one monotone
millisecond clock. Each trigger names the evidence for requesting work.
The proof says nothing about space, successful publication or a reply.
-/

namespace QuorumKit.Raft.Capture

/-- Every requested image advances the base and leaves room for the
first suffix index. This applies to a pressure request too. -/
theorem advances {p : Policy} {s : Sample} {request : Request} {why : Trigger}
    (start : choose p s request = .capture why) :
    p.valid ∧ s.valid ∧ s.base < s.applied ∧ s.applied + 1 ≤ 2^63 - 1 := by
  unfold choose at start
  split at start
  · contradiction
  next valid =>
    have checked : p.valid ∧ s.valid := by simpa using valid
    split at start
    · contradiction
    next changed =>
      -- Equal indexes took the unchanged branch. The remaining inequality
      -- follows from the checked order and the signed storage limit.
      have range := checked.2
      simp only [Sample.valid, Bool.and_eq_true, decide_eq_true_eq] at range
      have bound : s.applied ≤ lastCut := range.1.1.1.2
      have room : lastCut + 1 ≤ 2^63 - 1 := by decide
      exact ⟨checked.1, checked.2, by omega, Nat.le_trans (Nat.succ_le_succ bound) room⟩

/-- What must be true of the sample when this reason reaches the owner? -/
def Witness (p : Policy) (s : Sample) (request : Request) : Trigger → Prop
  | .manual => request = .manual
  | .pressure => request = .pressure
  | .recovered => request = .routine ∧ p.ageMs.isSome ∧ s.change = .recovered
  | .age => request = .routine ∧ ∃ tick limit, s.change = .since tick ∧
      p.ageMs = some limit ∧ tick + limit ≤ s.now
  | .entries => request = .routine ∧ p.gap ≤ s.entries ∧
      ∃ limit, p.entries = some limit ∧ limit ≤ s.entries
  | .bytes => request = .routine ∧ p.gap ≤ s.entries ∧
      ∃ limit size, p.bytes = some limit ∧ s.bytes = some size ∧ limit ≤ size

private theorem routine_witness {p : Policy} {s : Sample} {why : Trigger}
    (selected : routine p s = .capture why) : Witness p s .routine why := by
  -- The first true branch carries all of its own evidence. In particular,
  -- the byte case needs both a threshold and a measured length.
  simp only [routine] at selected
  split at selected
  next recovered =>
    cases selected
    simpa [Witness] using recovered
  next =>
    split at selected
    next due =>
      cases selected
      cases age : p.ageMs <;> cases change : s.change <;>
        simp [deadline, age, change, Witness] at due ⊢
      exact due
    next =>
      split at selected
      next count =>
        cases selected
        simpa [Witness, Option.any_eq_true] using count
      next =>
        split at selected
        next bytes =>
          cases selected
          cases limit : p.bytes <;> cases size : s.bytes <;>
            simp [limit, size, Witness] at bytes ⊢
          exact bytes
        next => split at selected <;> contradiction

theorem witness {p : Policy} {s : Sample} {request : Request} {why : Trigger}
    (selected : choose p s request = .capture why) : Witness p s request why := by
  obtain ⟨policy, sample, changed, _⟩ := advances selected
  simp [choose, policy, sample, Nat.ne_of_gt changed] at selected
  cases request with
  | routine => exact routine_witness selected
  | manual =>
    cases selected
    rfl
  | pressure =>
    cases selected
    rfl

/-- With all thresholds omitted, an ordinary event cannot request a cut. -/
theorem default_manual (s : Sample) (why : Trigger) :
    choose {} s .routine ≠ .capture why := by
  intro selected
  have cause := witness selected
  cases why <;> simp [Witness] at cause

/-- A store without a byte index cannot cause a byte-triggered capture. -/
theorem absent_bytes (p : Policy) (s : Sample) (missing : s.bytes = none) :
    choose p s .routine ≠ .capture .bytes := by
  intro selected
  have cause := witness selected
  simp [Witness, missing] at cause

/-- An expired age limit takes priority even below the routine gap.
Equality counts. No subtraction of clocks from different opens is needed. -/
theorem age_due {p : Policy} {s : Sample} {tick limit : Nat}
    (policy : p.valid) (sample : s.valid) (oldest : s.change = .since tick)
    (enabled : p.ageMs = some limit) (due : tick + limit ≤ s.now) :
    choose p s .routine = .capture .age := by
  have range := sample
  simp [Sample.valid, oldest] at range
  have changed : s.applied ≠ s.base := by omega
  simp [choose, policy, sample, changed, routine, deadline, enabled, oldest, due]

/-- A timer handed to the scheduler is in the future and fits its clock. -/
theorem wait_deadline {p : Policy} {s : Sample} {tick : Nat} {missing : Bool}
    (waiting : choose p s .routine = .wait (some tick) missing) :
    deadline p s = some tick ∧ s.now < tick ∧ tick ≤ lastTick := by
  unfold choose at waiting
  split at waiting
  · contradiction
  split at waiting
  · contradiction
  -- Earlier branches either requested a capture or refused a clock overflow.
  simp only [routine] at waiting
  split at waiting
  · contradiction
  split at waiting
  · contradiction
  next early =>
    split at waiting
    · contradiction
    split at waiting
    · contradiction
    split at waiting
    · contradiction
    next fits =>
      have alarm := (Decision.wait.inj waiting).1
      simp [alarm] at early fits
      exact ⟨alarm, early, fits⟩

end QuorumKit.Raft.Capture
