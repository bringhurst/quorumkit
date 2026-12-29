import QuorumKit.Sharding.Partition
import QuorumKit.Sharding.Selection
import QuorumKit.Sharding.History.Arc

/-!
# Does the last range lose a key at zero?

On the line every cut lies strictly after its predecessor. The last
one lands at the size of the ring. Moving that endpoint to zero gives
the same set of keys, even for a single range.
-/

namespace QuorumKit.Sharding.Partition
variable {size : Nat} (p : Partition size)

theorem first : p.cut 0 = 0 := by simp [cut]

theorem last : p.cut p.count = size := by
  have lt := Nat.mod_lt size p.positive
  rw [cut, Nat.min_eq_right (Nat.le_of_lt lt), Nat.div_add_mod]

theorem step (i : Nat) : p.cut (i + 1) = p.cut i + size / p.count +
    (if i < size % p.count then 1 else 0) := by
  -- The extra-key count advances by one until it reaches the remainder.
  simp only [cut, Nat.succ_mul]
  split <;> omega

theorem increasing {i j : Nat} (lt : i < j) : p.cut i < p.cut j := by
  -- Each row gets at least one key. Extra keys can only push later cuts forward.
  have width := Nat.div_pos p.fits p.positive
  have advance := Nat.mul_le_mul_right (size / p.count) lt
  rw [Nat.succ_mul] at advance
  simp only [cut]
  omega

private theorem limits (i : Fin p.count) :
    p.cut i.val < p.cut (i.val + 1) ∧ p.cut (i.val + 1) ≤ size := by
  refine ⟨p.increasing (by omega), ?_⟩
  by_cases final : i.val + 1 = p.count
  · simp [final, last]
  · have earlier := p.increasing (show i.val + 1 < p.count by omega)
    rw [last] at earlier
    omega

theorem contains_iff (i : Fin p.count) (key : Fin size) :
    (p.arc i).contains key ↔ p.cut i.val ≤ key.val ∧ key.val < p.cut (i.val + 1) := by
  obtain ⟨lt, fits⟩ := p.limits i
  -- Only the last cut wraps. Every start fits in the original key type.
  rw [Arc.contains_iff]
  simp only [arc, token, Fin.lt_def, Fin.le_def, Nat.mod_eq_of_lt (Nat.lt_of_lt_of_le lt fits)]
  by_cases final : p.cut (i.val + 1) = size
  · rw [final, Nat.mod_self]
    omega
  · rw [Nat.mod_eq_of_lt (show p.cut (i.val + 1) < size by omega)]
    omega

private theorem find (key : Fin size) (n : Nat) (past : key.val < p.cut n) :
    ∃ i < n, p.cut i ≤ key.val ∧ key.val < p.cut (i + 1) := by
  induction n with
  | zero =>
    rw [first] at past
    omega
  | succ n ih =>
    -- Strip the last row if the key lies before it. Otherwise n is its owner.
    by_cases earlier : key.val < p.cut n
    · obtain ⟨i, lt, hit⟩ := ih earlier
      exact ⟨i, by omega, hit⟩
    · exact ⟨n, by omega, by omega, past⟩

theorem covers (key : Fin size) : ∃ i, (p.arc i).contains key := by
  obtain ⟨i, lt, hit⟩ := p.find key p.count (by simp [last])
  exact ⟨⟨i, lt⟩, (p.contains_iff _ key).mpr hit⟩

private theorem disjoint {i j : Fin p.count} (earlier : i < j) (key : Fin size)
    (hit : (p.arc i).contains key) (other : (p.arc j).contains key) : False := by
  -- The earlier row excludes its right edge, even when the rows touch.
  rw [contains_iff] at hit other
  by_cases adjacent : i.val + 1 = j.val
  · rw [adjacent] at hit
    omega
  · have before := p.increasing (show i.val + 1 < j.val by omega)
    omega

theorem unique {i j : Fin p.count} (key : Fin size) (hit : (p.arc i).contains key)
    (other : (p.arc j).contains key) : i = j := by
  by_cases lt : i < j
  · exact False.elim (p.disjoint lt key hit other)
  by_cases gt : j < i
  · exact False.elim (p.disjoint gt key other hit)
  omega

theorem width (i : Fin p.count) : (p.arc i).width = size / p.count +
    (if i.val < size % p.count then 1 else 0) := by
  obtain ⟨lt, fits⟩ := p.limits i
  -- The last row ends at zero, so Arc.width adds back one full turn.
  have next := p.step i.val
  simp only [Arc.width, arc, token, Fin.lt_def, Nat.mod_eq_of_lt (Nat.lt_of_lt_of_le lt fits)]
  by_cases final : p.cut (i.val + 1) = size
  · rw [final, Nat.mod_self]
    split <;> omega
  · rw [Nat.mod_eq_of_lt (show p.cut (i.val + 1) < size by omega)]
    split <;> omega

theorem balanced (i j : Fin p.count) : (p.arc i).width ≤ (p.arc j).width + 1 := by
  rw [width, width]
  split <;> split <;> omega

/-- RangeMap.equal places cut i at i times the width, modulo the ring size. -/
theorem equal_cut (divides : size % p.count = 0) (i : Nat) :
    (p.token i).val = i * (size / p.count) % size := by
  simp [token, cut, divides]

/-- On an even division the two builders check the same ordered list of
assignments, down to the group and generation at each cut. -/
theorem equal_map (owners : List Nat) (generation : Nat) (length : owners.length = p.count)
    (divides : size % p.count = 0) :
    RangeMap.equal size owners generation = RangeMap.check (owners.zipIdx.map fun (group, i) =>
      Row.mk ⟨p.token i, p.token (i + 1)⟩ group generation) := by
  -- The partition witnesses discharge both guards in the equal-width builder.
  have positive := Nat.lt_of_lt_of_le p.positive p.fits
  have present : owners ≠ [] := by
    have := p.positive
    intro empty
    simp [empty] at length
    omega

  -- Identify the endpoint functions once. This also covers the final cut
  -- at the ring size, which both functions turn into zero.
  have same (i : Nat) : Fin.mk (i * (size / p.count) % size) (Nat.mod_lt _ positive) = p.token i :=
    Fin.ext (p.equal_cut divides i).symm

  simp [RangeMap.equal, positive, present, length, divides, same, guard]

end QuorumKit.Sharding.Partition
