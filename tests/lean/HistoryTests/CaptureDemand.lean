import QuorumKit.Raft.History.Snapshot.Demand

/-!
# Two callers wait for Alice's book

The last image covers 10. The worker has frozen 20. Bob asks for 19.
While he waits the voter applies 21, then 22. Alice's old job can no
longer publish through the synchronous writer.
-/

namespace QuorumKit.Raft.Capture.Examples

private def first : Demand := ⟨10, 20, 20, 20⟩
private def later : Demand := { first with applied := 21 }
private def latest : Demand := { later with applied := 22, wanted := 21 }

example : first.request 10 = ⟨.covered, 20⟩ := by decide
example : first.request 19 = ⟨.join, 20⟩ := by decide
example : first.request 21 = ⟨.behind, 20⟩ := by decide
example : later.request 19 = ⟨.defer, 20⟩ := by decide
example : later.request 0 = ⟨.defer, 21⟩ := by decide
example : latest.request 19 = ⟨.defer, 21⟩ := by decide
example : latest.request 0 = ⟨.defer, 22⟩ := by decide

-- The old worker has returned. Even a newly installed image covering
-- Bob's request can leave Carol waiting for the next capture.
private def released : Demand := { latest with running := 0, base := 20 }
example : released.request 19 = ⟨.covered, 21⟩ := by decide
example : released.request 21 = ⟨.ready, 21⟩ := by decide
example : released.request 0 = ⟨.ready, 22⟩ := by decide
example : Demand.request { released with base := 22 } 21 = ⟨.covered, 0⟩ := by decide

example : first.request (lastCut + 1) = ⟨.invalid, 20⟩ := by decide
example : Demand.request { first with applied := 19 } 19 = ⟨.invalid, 20⟩ := by decide
example : Demand.request { first with applied := lastCut } 0 = ⟨.defer, lastCut⟩ := by decide

end QuorumKit.Raft.Capture.Examples
