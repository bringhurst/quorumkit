import QuorumKit.SegmentedLog.History.RepairProgress

/-!
# Which missing service can strand a repair?

Each run reaches a safe state with a missing record. Repeat the given
cycle forever. Every cycle ends at exactly the same five cursors and
credit limits. Every intermediate step also preserves safety.
-/

namespace HistoryTests.RepairProgress
open QuorumKit.SegmentedLog.Stream

private def feed : Feed := ⟨⟨7, 1⟩, [[42, 0, 255]]⟩
private def grant : Window := ⟨1, 3⟩
private def frame := Event.receive feed.id 0 [42, 0, 255]
private def ack := Event.ack feed.id 1 grant
private def play (flow : Flow) (events : List Event) := events.foldl (·.step feed ·) flow
private def initial : Flow := { edge := grant }

private def stalled (before cycle : List Event) (window := grant) : Bool :=
  let flow := play { edge := window } before
  !cycle.isEmpty && flow.committed < feed.records.length && play flow cycle == flow

-- A record cannot fit in the byte grant. A missing scheduler wakeup
-- leaves even the full grant unused. Losing the source strands the frame.
#guard stalled [] [.send, .flush] ⟨1, 2⟩
#guard stalled [] [.flush, .commit 1]
#guard stalled [.send] [.send, .flush]

-- Crash between delivery and each flush, or leave the disk stalled.
#guard stalled [.send] [frame, .restart, .flush]
#guard stalled [.send, frame] [.send, frame, ack]

-- Lose every ACK. Then let ACKs through and stall the metadata group.
#guard stalled [.send, frame, .flush] [.flush, .commit 1]
#guard stalled [.send, frame, .flush, ack] [ack, .flush]
#guard (play initial [.send, frame, .flush, ack, .commit 1]).committed == 1

/-- Safety also covers a partial iteration, including any number of
restarts. No fairness assumption enters this argument. -/
example (window : Window) (events : List Event) : Safe feed (play { edge := window } events) :=
  (start window).replay events

end HistoryTests.RepairProgress
