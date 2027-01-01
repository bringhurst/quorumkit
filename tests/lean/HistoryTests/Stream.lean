import QuorumKit.SegmentedLog.History

/-!
# Where did the ACK go?

Cut power after staging the second record. The repair disk needs that
record again. Lose the ACK after saving it. This time the disk should
answer the retry from its durable prefix.
-/

namespace HistoryTests.Stream
open QuorumKit.SegmentedLog
open QuorumKit.SegmentedLog.Stream

private def source : Feed := ⟨⟨42, 7⟩, [[10, 11], [12, 13, 14], [15]]⟩
private def first := Event.receive source.id 0 [10, 11]
private def second := Event.receive source.id 1 [12, 13, 14]
private def large : Window := ⟨2, 5⟩
private def small : Window := ⟨1, 1⟩

private def run (events : List Event) (window := large) : Flow :=
  events.foldl (fun flow event => flow.step source event) { edge := window }

-- One byte short, then one record short. A flush at C returns no
-- credit to the sender until the ACK gets through.
#guard (run [.send, .send] ⟨2, 4⟩).sent == 1
#guard (run [.send, .send] ⟨1, 5⟩).sent == 1
#guard (run [.send, .send, second]).received == 0
#guard (run [.send, .receive source.id 0 [12]]).received == 0
#guard (run [.send, .receive ⟨42, 6⟩ 0 [10, 11]]).received == 0
#guard (run [.send, first, first]).received == 1
#guard (run [.send, .send, first, second, .ack source.id 2 large, .send]).sent == 2
#guard (run [.send, .send, first, second, .flush, .send]).sent == 2

private def shrinking := [Event.send, .send, first, .flush, .ack source.id 1 small]

-- Replacing the byte edge with the smaller offer strands record two.
#guard source.bytes 1 + small.bytes < source.bytes 2
#guard (run shrinking).edge == large
#guard (run (shrinking ++ [second])).received == 2
#guard (run (shrinking ++ [second, .restart])).received == 1

-- The second record counts once until the disk flushes it or crashes.
#guard (run (shrinking ++ [second, second])).unflushed source == ⟨1, 3⟩
#guard (run (shrinking ++ [second, .restart])).unflushed source == ⟨0, 0⟩
#guard (run (shrinking ++ [second, .flush])).unflushed source == ⟨0, 0⟩

-- With just one record credit, an empty body can fill the queue.
private def blank : Feed := ⟨⟨42, 8⟩, [[], [15]]⟩
private def openBlank : Flow := { edge := ⟨1, 1⟩ }
private def queued := (openBlank.step blank .send).step blank (.receive blank.id 0 [])
#guard queued.unflushed blank == ⟨1, 0⟩
#guard (queued.step blank .send).sent == 1

private def lost := shrinking ++ [second, .restart, second, .flush, .restart, second]
private def recovered := lost ++ [.ack source.id 2 small, .commit 2, .ack source.id 1 large]

#guard (run lost).durable == 2 && (run lost).acknowledged == 1
#guard (run (lost ++ [.commit 2])).committed == 0
#guard (run (lost ++ [.ack ⟨42, 6⟩ 2 small])).acknowledged == 1
#guard (run recovered).committed == 2 && (run recovered).acknowledged == 2
#guard (run (recovered ++ [.send])).sent == 3

example : openStream 1 true [source.id] ⟨43, 7⟩ = .error .busy := by rfl
example : openStream 1 false [source.id] ⟨43, 7⟩ = .error .missing := by rfl
example : openStream 2 true [source.id] source.id = .error .duplicate := by rfl

-- The second frame in a segment starting at 24 occupies log offset 25.
-- A conflicting segment header cannot give the same offset to request 43.
private def segment : Segment := ⟨1, 3, 1, 24, 1, [1, 2, 3]⟩
private def request : AppendRecord Nat := ⟨42, 15, segment.address 1⟩
private def overlap := { segment with number := 4, start := 25 }

#guard request.position == ⟨1, 25⟩
#guard (record [request] ⟨43, 16, overlap.address 0⟩).isNone

-- A reconnect with the same number and different bytes is a conflict.
#guard retry [request] none 15 == .unknown
#guard retry [request] (some 42) 12 == .conflict
#guard retry [request] (some 42) 15 == .committed request.position
#guard (record [request] { request with position.offset := 26 }).isNone
#guard (record [request] { request with request := 43 }).isNone

end HistoryTests.Stream
