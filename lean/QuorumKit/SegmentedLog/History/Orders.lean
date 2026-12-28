import QuorumKit.SegmentedLog.Orders

/-!
# Can a later sale change Bo's answer?

Look at the newest entry in the saved image. It must have a fresh
number and position. Every earlier number still finds the same entry.
-/

namespace QuorumKit.SegmentedLog.History

variable {Value : Type} {sales next : List (Sale Value)} {sale : Sale Value}

private theorem fresh (saved : record sales sale = some next) :
    next = sale :: sales ∧ ∀ prior ∈ sales, prior.order ≠ sale.order ∧ prior.position ≠ sale.position := by
  simp only [record] at saved
  split at saved
  · contradiction
  · rename_i available
    cases saved
    simpa using available

theorem original_receipt [DecidableEq Value] (saved : record sales sale = some next) :
    retry next (some sale.order) sale.value = .receipt sale.position := by
  simp [retry, (fresh saved).1]

theorem prior_receipt [DecidableEq Value] {prior : Sale Value} (saved : record sales sale = some next)
    (existsBefore : prior ∈ sales) :
    retry next (some prior.order) prior.value = retry sales (some prior.order) prior.value := by
  obtain ⟨rfl, unique⟩ := fresh saved
  have different := (unique prior existsBefore).1.symm
  simp [retry, different]

theorem unique_sales (saved : record sales sale = some next)
    (orders : (sales.map Sale.order).Nodup) (positions : (sales.map Sale.position).Nodup) :
    (next.map Sale.order).Nodup ∧ (next.map Sale.position).Nodup := by
  obtain ⟨rfl, unique⟩ := fresh saved
  simp [orders, positions]
  exact ⟨fun prior member => (unique prior member).1, fun prior member => (unique prior member).2⟩

end QuorumKit.SegmentedLog.History
