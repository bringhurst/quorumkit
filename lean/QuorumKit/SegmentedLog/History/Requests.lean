import QuorumKit.SegmentedLog.Requests

/-!
# Can a later append change Bob's answer?

The newest entry must have a fresh request ID and position. Every
earlier ID still finds the same record, even on a retry with bad bytes.
-/

namespace QuorumKit.SegmentedLog.History

variable {Value : Type} {records next : List (AppendRecord Value)} {item : AppendRecord Value}

theorem recorded (saved : record records item = some next) :
    next = item :: records ∧ ∀ prior ∈ records,
      prior.request ≠ item.request ∧ prior.position ≠ item.position := by
  simp only [record] at saved
  split at saved
  · contradiction
  · rename_i available
    cases saved
    -- The failed collision check rules out both kinds of reuse for every row.
    simpa using available

theorem original_position [DecidableEq Value] (saved : record records item = some next) :
    retry next (some item.request) item.value = .committed item.position := by
  simp [retry, (recorded saved).1]

theorem prior_result [DecidableEq Value] {prior : AppendRecord Value}
    (saved : record records item = some next) (existsBefore : prior ∈ records) (payload : Value) :
    retry next (some prior.request) payload = retry records (some prior.request) payload := by
  obtain ⟨rfl, unique⟩ := recorded saved
  have different := (unique prior existsBefore).1.symm

  -- The new head cannot match. Both searches now start in the old table.
  simp [retry, different]

theorem unique_records (saved : record records item = some next)
    (requests : (records.map AppendRecord.request).Nodup)
    (positions : (records.map AppendRecord.position).Nodup) :
    (next.map AppendRecord.request).Nodup ∧ (next.map AppendRecord.position).Nodup := by
  obtain ⟨rfl, unique⟩ := recorded saved
  simp [requests, positions]
  exact ⟨fun prior member => (unique prior member).1, fun prior member => (unique prior member).2⟩

end QuorumKit.SegmentedLog.History
