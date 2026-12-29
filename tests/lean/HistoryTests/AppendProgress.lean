import QuorumKit.SegmentedLog.History.AppendProgress
import QuorumKit.SegmentedLog.History.Roll

/-!
# Can the south office wait forever?

Drop the archive's ACK, leave the metadata service without a majority
and stop the producer's timer in separate runs. None of the stalls can
authorize a reply with a new position.
-/

namespace HistoryTests.AppendProgress
open QuorumKit.SegmentedLog

private def segment : Segment := ⟨7, 0, 1, 0, 1, [1, 2, 3]⟩
private def before : Journal UInt8 := ⟨segment, segment, []⟩
private def item : AppendRecord UInt8 := ⟨42, 42, segment.address 0⟩
private def writer : Writer segment (AppendRecord UInt8) := { issued := [item] }
private def pair := (writer.hear ⟨segment, 1, 1⟩).hear ⟨segment, 2, 1⟩
private def ready := pair.hear ⟨segment, 3, 1⟩
private def saved := { before with results := [item] }

-- Without the archive, even repeated replies leave the count at zero.
-- A stalled apply worker leaves the producer waiting after all three ACKs.
#guard (pair.hear ⟨segment, 1, 1⟩).committed == 0
#guard (before.commit pair 0).isNone
#guard before.commit ready 0 == some (saved, item)

private def wait (events : List (AppendWait.Event UInt8)) :=
  events.foldl (AppendWait.step 42 42) .queued

#guard wait [.idle, .stop, .admission] == .done .refused
#guard wait [.admission, .result before, .idle] == .admitted
#guard wait [.admission, .idle, .stop, .result saved] == .done .unknown
#guard wait [.admission, .result saved, .stop] == .done (.applied item.position)
#guard wait [.admission, .result { saved with results := [{ item with value := 43 }] }] == .admitted

-- The coordinator can neither publish without a report nor skip the
-- metadata commit that links the new writer to the seal.
private def plan : Plan := ⟨8, segment, 2, [2, 3, 4]⟩
private def intent : Roll UInt8 := ⟨plan, .closing⟩
private def sealedSlot := intent.publish plan [⟨segment, 3, [42]⟩]

#guard (intent.publish plan []).resume == some .fence
#guard (intent.link plan).resume == some .fence
#guard sealedSlot.resume == some .publishLink
#guard (sealedSlot.publish plan []).resume == some .publishLink
#guard (sealedSlot.link plan).resume == some (.done (segment.successor 1 2 [2, 3, 4]))

end HistoryTests.AppendProgress
