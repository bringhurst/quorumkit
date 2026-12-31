import QuorumKit.HistoryChecks.Native
import QuorumKit.HistoryChecks.Proofs.ReplicatedLog

/-!
# What does the native comparison establish?

The C adapter passes the counts of records in two trusted prefixes. Once
they match the starting offsets, concatenation gives the same lists as
`restore`. Comparing this pair once suffices for the full prefix contract.
-/

namespace QuorumKit.HistoryChecks.Native
open ReplicatedLog

variable {a b base₁ base₂ count₁ count₂ : UInt64}

theorem ready_iff : coverage a base₁ count₁ b base₂ count₂ = 0 ↔
    a = b ∧ base₁ = count₁ ∧ base₂ = count₂ := by
  -- Reject unrelated logs before asking either reader for more evidence.
  by_cases same : a = b
  · by_cases first : base₁ = count₁ <;> simp [coverage, same, first]
  · simp [coverage, same]

/-- Report the left gap first when both readings need a prefix. -/
theorem need_left_iff : coverage a base₁ count₁ b base₂ count₂ = 1 ↔
    a = b ∧ base₁ ≠ count₁ := by
  by_cases same : a = b
  · by_cases first : base₁ = count₁
    · by_cases second : base₂ = count₂ <;> simp [coverage, same, first, second]
    · simp [coverage, same, first]
  · simp [coverage, same]

theorem need_right_iff : coverage a base₁ count₁ b base₂ count₂ = 2 ↔
    a = b ∧ base₁ = count₁ ∧ base₂ ≠ count₂ := by
  by_cases same : a = b
  · by_cases first : base₁ = count₁ <;> simp [coverage, same, first]
  · simp [coverage, same]

/-- A matching prefix must cover all positions before `base`, even when
both readers start at the same nonzero offset. -/
theorem restored (prior tail : Array ByteArray) (reader : Nat)
    (length : prior.size = base₁.toNat) :
    restore (some prior.toList) ⟨reader, base₁.toNat, tail.toList⟩ =
      some ⟨reader, (prior ++ tail).toList⟩ := by
  simp [restore, length, guard]

theorem agreement_iff (left right : Array ByteArray) : difference left right = none ↔
    Specification.PrefixAgreement [left.toList, right.toList] := by
  -- Comparing either list with itself adds no constraint. The reversed
  -- pair asks for the same two possible prefix orders.
  simp [difference, difference_iff, Specification.PrefixAgreement, or_comm]

theorem check_iff (left right : Array ByteArray) (first second : Nat) :
    difference left right = none ↔
      check [⟨first, left.toList⟩, ⟨second, right.toList⟩] = none := by
  rw [ReplicatedLog.check_iff, agreement_iff]
  rfl

/-- The caller can use the returned offset to fetch both byte strings.
All earlier offsets agree, including positions holding empty records. -/
theorem conflict {left right : Array ByteArray} {offset : Nat}
    (found : difference left right = some offset) :
    ∃ x y, left[offset]? = some x ∧ right[offset]? = some y ∧
      x ≠ y ∧ ∀ j < offset, left[j]? = right[j]? := by
  obtain ⟨i, x, y, index, first, second, different, before⟩ :=
    first_difference (position := 0) (left := left.toList) (right := right.toList) found
  rw [Nat.zero_add] at index
  subst i
  exact ⟨x, y, by simpa using first, by simpa using second, different, by simpa using before⟩

private theorem decoded (text : String) : String.fromUTF8? text.toUTF8 = some text := by
  simp [String.fromUTF8?, text.isValidUTF8]

/-- Success covers the entire counted input. In particular a zero byte
cannot hide a suffix or end the recording early. The host copies every
byte to the array before calling `checkHistory`. -/
theorem recording_pass (bytes : ByteArray) : (checkHistory bytes).1 = 0 ↔
    ∃ text : String, text.toUTF8 = bytes ∧ Recording.check text = .pass := by
  constructor
  · intro ok
    cases read : String.fromUTF8? bytes with
    | none =>
      simp only [checkHistory, read] at ok
      contradiction
    | some text =>
      refine ⟨text, ?_, ?_⟩
      · -- The UTF-8 decoder stores exactly the original bytes.
        unfold String.fromUTF8? at read
        split at read <;> cases read
        rfl
      · cases verdict : Recording.check text <;> simp [checkHistory, read, verdict] at ok ⊢
  · rintro ⟨text, rfl, passed⟩
    simp only [checkHistory, decoded, passed]

/-- Preserve the first missing sequence in the diagnostic. The C caller
can read the status even if it provided no space for this message. -/
theorem recording_gap {text : String} {number : Nat} (gap : Recording.check text = .missing number) :
    checkHistory text.toUTF8 = (2, s!"incomplete: missing event {number}") := by
  simp only [checkHistory, decoded, gap]

end QuorumKit.HistoryChecks.Native
