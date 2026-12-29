import QuorumKit.SegmentedLog.Requests

/-!
# Can a later charge change Bob's answer?

Look at the newest entry in the saved image. It must have a fresh
number and position. Every earlier number still finds the same entry.
-/

namespace QuorumKit.SegmentedLog.History

variable {Value : Type} {charges next : List (Charge Value)} {charge : Charge Value}

private theorem fresh (saved : record charges charge = some next) :
    next = charge :: charges ∧ ∀ prior ∈ charges, prior.request ≠ charge.request ∧ prior.position ≠ charge.position := by
  simp only [record] at saved
  split at saved
  · contradiction
  · rename_i available
    cases saved
    simpa using available

theorem original_receipt [DecidableEq Value] (saved : record charges charge = some next) :
    retry next (some charge.request) charge.value = .receipt charge.position := by
  simp [retry, (fresh saved).1]

theorem prior_receipt [DecidableEq Value] {prior : Charge Value} (saved : record charges charge = some next)
    (existsBefore : prior ∈ charges) :
    retry next (some prior.request) prior.value = retry charges (some prior.request) prior.value := by
  obtain ⟨rfl, unique⟩ := fresh saved
  have different := (unique prior existsBefore).1.symm
  simp [retry, different]

theorem unique_charges (saved : record charges charge = some next)
    (requests : (charges.map Charge.request).Nodup) (positions : (charges.map Charge.position).Nodup) :
    (next.map Charge.request).Nodup ∧ (next.map Charge.position).Nodup := by
  obtain ⟨rfl, unique⟩ := fresh saved
  simp [requests, positions]
  exact ⟨fun prior member => (unique prior member).1, fun prior member => (unique prior member).2⟩

end QuorumKit.SegmentedLog.History
