import QuorumKit.Raft.Capture.Demand

/-!
# Who can stop waiting for the book?

The host reports only complete local cuts in `base`. A worker returning
bytes or a backup worker returning a receipt cannot advance that field.
The proof follows one request through later requests and changes of base.
-/

namespace QuorumKit.Raft.Capture.Demand

variable {d : Demand} {minimum : Nat}

private theorem fits (checked : d.valid) (reached : minimum ≤ d.applied) :
    minimum ≤ lastCut ∧ d.target minimum ≤ d.applied := by
  simp [valid] at checked
  unfold target
  split <;> omega

/-- Refuse a future minimum without crowding out an earlier request. -/
theorem behind (checked : d.valid) (future : d.applied < minimum) (legal : minimum ≤ lastCut) :
    d.request minimum = ⟨.behind, d.pending⟩ := by
  simp [request, checked, future, Nat.not_lt.mpr legal]

/-- Publication through the original target is necessary and sufficient.
A job still encoding that position does not satisfy the caller. -/
theorem covered_iff (checked : d.valid) (reached : minimum ≤ d.applied) :
    (d.request minimum).place = .covered ↔ d.target minimum ≤ d.base := by
  have limit := (fits checked reached).1
  simp [request, checked, Nat.not_lt.mpr limit, Nat.not_lt.mpr reached]
  split
  next saved => simp [saved]
  next missing =>
    split
    · simp [missing]
    · split <;> simp [missing]

/-- Exactly one job can take a new request. A prefix applied after the
freeze rules out a join even when the caller only asked for an old fee. -/
theorem busy (checked : d.valid) (reached : minimum ≤ d.applied)
    (needed : d.base < d.target minimum) (running : d.running ≠ 0) :
    (d.request minimum).place = if d.running = d.applied then .join else .defer := by
  have limit := (fits checked reached).1
  simp [request, checked, Nat.not_lt.mpr limit, Nat.not_lt.mpr reached, Nat.not_le.mpr needed, running]
  split <;> rfl

/-- Once the previous worker releases its slot, an uncovered request
can try for resources. The host still has to reserve those resources. -/
theorem idle (checked : d.valid) (reached : minimum ≤ d.applied)
    (needed : d.base < d.target minimum) (free : d.running = 0) :
    (d.request minimum).place = .ready := by
  have limit := (fits checked reached).1
  simp [request, checked, Nat.not_lt.mpr limit, Nat.not_lt.mpr reached, Nat.not_le.mpr needed, free]

/-- One index represents the whole queue. It names a real applied
position and covers every request that still needs a save. -/
theorem coalesced (checked : d.valid) (reached : minimum ≤ d.applied) :
    let next := (d.request minimum).wanted
    next ≤ d.applied ∧
    (next = 0 ↔ d.wanted ≤ d.base ∧ d.target minimum ≤ d.base) ∧
    (next ≠ 0 → next = max d.wanted (d.target minimum)) := by
  obtain ⟨limit, targetFits⟩ := fits checked reached
  have old : d.wanted ≤ d.applied := by
    simp [valid] at checked
    omega
  -- A request already on disk can remove only earlier covered work.
  -- All three writer states keep the same maximum for a missing cut.
  simp [request, checked, Nat.not_lt.mpr limit, Nat.not_lt.mpr reached, pending]
  split
  · split <;> dsimp only <;> omega
  · split
    · dsimp only
      omega
    · split <;> dsimp only <;> omega

/-- A failed worker or a publication short of either requested index
leaves work for the next visit. The new base can cover both at once. -/
theorem after_save (checked : d.valid) (reached : minimum ≤ d.applied)
    {base : Nat} (forward : d.base ≤ base) :
    let next := { d with wanted := (d.request minimum).wanted, running := 0, base := base }
    next.pending = 0 ↔ d.wanted ≤ base ∧ d.target minimum ≤ base := by
  -- If the queue was already empty, monotonicity keeps it empty.
  -- Otherwise the maximum fits exactly when both requests fit.
  obtain ⟨_, empty, full⟩ := coalesced checked reached
  simp only [pending]
  by_cases done : (d.request minimum).wanted = 0
  · obtain ⟨earlier, latest⟩ := empty.mp done
    split <;> omega
  · have greatest := full done
    split <;> omega

/-- Follow one owner until close. An observation can replace the running
job, move the applied index or report a durable cut. Every request must
reach application first. A refusal leaves the previous queue alone. -/
inductive Follows : Demand → Demand → Prop where
  | start (initial : Demand) : Follows initial initial
  | observe {first before next : Demand} (past : Follows first before)
      (forward : before.base ≤ next.base) (keep : next.wanted = before.pending) :
      Follows first next
  | ask {first before : Demand} {index : Nat} (past : Follows first before)
      (checked : before.valid) (reached : index ≤ before.applied) :
      Follows first { before with wanted := (before.request index).wanted }

/-- Once accepted, a minimum stays covered by either the published image
or the single pending index. A later, smaller request cannot erase it. -/
theorem Follows.carries {first next : Demand} (run : Follows first next) {index : Nat}
    (known : index ≤ first.base ∨ index ≤ first.wanted) :
    index ≤ next.base ∨ index ≤ next.wanted := by
  -- Carry both alternatives. A successful save moves the witness from
  -- the queue into the base, where every later observation preserves it.
  induction run with
  | start => exact known
  | observe past forward keep ih =>
    rw [keep]
    unfold pending
    split <;> omega
  | @ask before minimum past checked reached ih =>
    obtain ⟨_, empty, full⟩ := coalesced checked reached
    dsimp only
    by_cases done : (before.request minimum).wanted = 0
    · have saved := (empty.mp done).1
      omega
    · have greatest := full done
      omega

/-- Any later empty queue has a published cut through this caller's
original target. Moving the writer or its timeout cannot empty it. -/
theorem drained {next : Demand} (checked : d.valid) (reached : minimum ≤ d.applied)
    (run : Follows { d with wanted := (d.request minimum).wanted } next)
    (empty : next.pending = 0) : d.target minimum ≤ next.base := by
  have tracked : d.target minimum ≤ d.base ∨ d.target minimum ≤ (d.request minimum).wanted := by
    obtain ⟨_, clear, full⟩ := coalesced checked reached
    by_cases done : (d.request minimum).wanted = 0
    · exact Or.inl (clear.mp done).2
    · exact Or.inr ((full done).symm ▸ Nat.le_max_right _ _)
  have survives := run.carries (index := d.target minimum) tracked
  unfold pending at empty
  split at empty <;> omega

end QuorumKit.Raft.Capture.Demand
