import QuorumKit.SWIM.History.Exchange

/-!
# What did the new arrival miss?

C has the old arrival for 10. A sent the leave once and the packet
was lost. Copying only pending reports leaves C with the wrong row.
-/

namespace HistoryTests.Exchange
open QuorumKit.SWIM

private def arrived : Report := ⟨10, 3, .alive⟩
private def left : Report := ⟨10, 3, .left⟩
private def sender := Gossip.record { copies := 1 } left
private def receiver := Gossip.record { copies := 1 } arrived
private def afterLoss := (sender.attach 1 ⟨3, .ping ⟨1, 1, 1, 3⟩⟩).1

example : afterLoss.pending = [] := by cbv
example : (receiver.receive (afterLoss.pending.map Gossip.Entry.report)).snapshot = [arrived] := by cbv
example : (afterLoss.exchange receiver).2.snapshot = [left] := by cbv
example : ((afterLoss.exchange receiver).2.receive [arrived]).snapshot = [left] := by cbv
example : (Owner.join 10).leave.restart = none := by decide
example : (Owner.mk 9 7 false).restart = some ⟨9, 8, false⟩ := by decide

end HistoryTests.Exchange
