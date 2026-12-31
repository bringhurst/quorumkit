import QuorumKit.Sharding.Arc

/-!
# Could two owners miss the same overlap?

Try [12,4) and [2,8). The first interval contains the start of the
second. Show that every overlap has a witness at one of the two starts.
-/

namespace QuorumKit.Sharding.Arc
variable {size : Nat} {arc other left right : Arc size} {cut : Fin size}

theorem starts (arc : Arc size) : arc.contains arc.start := by
  simp [contains]

theorem contains_iff {key : Fin size} : arc.contains key ↔
    (arc.start < arc.stop ∧ arc.start ≤ key ∧ key < arc.stop) ∨
    (arc.stop ≤ arc.start ∧ (arc.start ≤ key ∨ key < arc.stop)) := by
  unfold contains
  split <;> simp only [decide_eq_true_eq] <;> omega

theorem overlap_iff : arc.overlaps other ↔ ∃ key, arc.contains key ∧ other.contains key := by
  simp only [overlaps, Bool.or_eq_true]
  constructor
  · rintro (startsInside | endsInside)
    · exact ⟨other.start, startsInside, other.starts⟩
    · exact ⟨arc.start, arc.starts, endsInside⟩
  · rintro ⟨key, inFirst, inSecond⟩
    simp only [contains_iff] at *
    omega

theorem within_iff : arc.within other ↔ ∀ key, arc.contains key → other.contains key := by
  simp only [within, Bool.or_eq_true, decide_eq_true_eq, Bool.not_eq_true',
    ← Bool.not_eq_true, overlap_iff]
  constructor
  · rintro (full | gap) key member
    · simp [contains, full]
      omega
    · apply Classical.byContradiction
      intro outside
      apply gap
      refine ⟨key, member, ?_⟩
      simp only [contains_iff] at *
      omega
  · intro contained
    by_cases full : other.start = other.stop
    · exact .inl full
    · right
      rintro ⟨key, member, gap⟩
      have inside := contained key member
      simp only [contains_iff] at inside gap
      omega

private theorem children (divided : arc.split cut = some (left, right)) :
    (arc.contains cut ∧ cut ≠ arc.start) ∧
    ⟨arc.start, cut⟩ = left ∧ ⟨cut, arc.stop⟩ = right := by
  unfold split at divided
  split at divided
  · rename_i inside
    exact ⟨by simpa using inside, Prod.mk.inj (Option.some.inj divided)⟩
  · contradiction

/-- The shared end belongs to the second child. This also covers a cut at zero. -/
theorem split_keys (divided : arc.split cut = some (left, right)) (key : Fin size) :
    (arc.contains key ↔ left.contains key ∨ right.contains key) ∧
    ¬ (left.contains key ∧ right.contains key) := by
  obtain ⟨⟨inside, different⟩, rfl, rfl⟩ := children divided
  simp only [contains_iff] at inside ⊢
  omega

theorem rejoin (divided : arc.split cut = some (left, right)) : left.join right = some arc := by
  have disjoint : ¬ left.overlaps right := by
    rw [overlap_iff]
    rintro ⟨key, both⟩
    exact (split_keys divided key).2 both

  obtain ⟨_, rfl, rfl⟩ := children divided
  simp [join, adjacent, disjoint]

theorem split_width (divided : arc.split cut = some (left, right)) :
    left.width + right.width = arc.width := by
  obtain ⟨⟨inside, different⟩, rfl, rfl⟩ := children divided
  rw [contains_iff] at inside
  simp only [width]
  split <;> split <;> split <;> omega

/-- The midpoint crosses zero at most once. -/
private theorem middle (arc : Arc size) (fits : arc.width ≤ size) :
    let mid := arc.start.val + arc.width / 2
    mid % size = mid ∨ size ≤ mid ∧ mid % size = mid - size := by
  intro mid
  by_cases short : mid < size
  · exact .inl (Nat.mod_eq_of_lt short)
  · refine .inr ⟨by omega, ?_⟩
    rw [Nat.mod_eq_sub_mod (by omega : size ≤ mid)]
    exact Nat.mod_eq_of_lt (by omega)

theorem halves (divided : arc.halve = some (left, right)) :
    arc.split right.start = some (left, right) ∧ left.width = right.width := by
  by_cases even : arc.width % 2 = 0
  · let cut : Fin size := ⟨(arc.start.val + arc.width / 2) % size,
      Nat.mod_lt _ (Nat.zero_lt_of_lt arc.start.isLt)⟩
    have splitAt : arc.split cut = some (left, right) := by simpa [halve, even, cut] using divided
    have total := split_width splitAt
    obtain ⟨⟨_, different⟩, rfl, rfl⟩ := children splitAt
    refine ⟨splitAt, ?_⟩

    have fits : arc.width ≤ size := by
      unfold width
      split <;> omega
    have mid : cut.val = arc.start.val + arc.width / 2 ∨
        size ≤ arc.start.val + arc.width / 2 ∧ cut.val = arc.start.val + arc.width / 2 - size :=
      middle arc fits

    have half : (Arc.mk arc.start cut).width = arc.width / 2 := by
      rw [width]
      dsimp only
      split <;> omega
    omega
  · simp [halve, even] at divided

/-- A host can check a proposed cut by comparing the widths. The only
cut that passes is the midpoint used by `halve`, including across zero. -/
theorem halve_iff : arc.halve = some (left, right) ↔
    arc.split right.start = some (left, right) ∧ left.width = right.width := by
  refine ⟨halves, ?_⟩
  rintro ⟨divided, equal⟩
  have total := split_width divided
  have even : arc.width % 2 = 0 := by omega
  have half : arc.width / 2 = left.width := by omega

  -- Walking the left child's width from the parent start reaches the
  -- cut. If the child crosses zero, remove one full turn first.
  suffices midpoint : (arc.start.val + left.width) % size = right.start.val by
    simp only [halve, even, ↓reduceIte, half, midpoint, Fin.eta]
    exact divided

  generalize right.start = cut at divided
  obtain ⟨⟨_, different⟩, rfl, rfl⟩ := children divided
  simp only [width]
  split
  · rw [Nat.add_sub_of_le (by omega), Nat.mod_eq_of_lt cut.isLt]
  · rw [show arc.start.val + (size - arc.start.val + cut.val) = size + cut.val by omega,
      Nat.add_mod_left, Nat.mod_eq_of_lt cut.isLt]

end QuorumKit.Sharding.Arc
