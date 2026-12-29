import QuorumKit.HistoryChecks.Consensus
import QuorumKit.HistoryChecks.Proofs.Native

/-!
# Can two customers catch a double sale?

Try the same pair of names in a log and in a single drawing. The log
can hold both names at different positions. One drawing has one winner.
-/

namespace HistoryTests.Readers
open QuorumKit.HistoryChecks

private def ada : ReplicatedLog.Reading String := ⟨10, ["Moon", "Steve"]⟩
private def bo : ReplicatedLog.Reading String := ⟨20, ["Moon"]⟩
private def charlie : ReplicatedLog.Reading String := ⟨30, ["Moon", "Shirley", "Ada"]⟩

#guard ReplicatedLog.check [ada, bo] == none
#guard ReplicatedLog.check [bo, ada, charlie] == some ⟨10, 30, 1⟩
#guard ReplicatedLog.check (Entry := Nat) [] == none

private def tail : ReplicatedLog.Suffix String := ⟨10, 1, ["Steve"]⟩

#guard ReplicatedLog.restore none tail == none
#guard ReplicatedLog.restore (some []) tail == none
#guard ReplicatedLog.restore (some bo.records) tail == some ada

-- Bob starts at offset one. He needs the prior record even if Alice
-- has a complete copy. His own trusted prefix can expose a conflict.
#guard Native.coverage 7 0 0 7 1 0 == 2
#guard Native.coverage 7 1 0 7 1 0 == 1
#guard Native.coverage 7 0 0 8 1 0 == 3
#guard Native.coverage 7 0 0 7 1 1 == 0

private def emptyRecord := ByteArray.empty
private def correction := ByteArray.mk #[0, 255, 42]

#guard Native.difference #[emptyRecord, correction] #[emptyRecord] == none
#guard Native.difference #[emptyRecord, correction] #[emptyRecord, .mk #[0, 255, 43]] == some 1
#guard Native.difference #[correction] #[emptyRecord, correction] == some 0

private def drawing := Consensus.check ["Steve", "Shirley"]

#guard drawing [] == none
#guard drawing [⟨1, "Steve"⟩, ⟨2, "Steve"⟩] == none
#guard drawing [⟨1, "Steve"⟩, ⟨1, "Steve"⟩] == some (.repeated 1)
#guard drawing [⟨1, "Steve"⟩, ⟨2, "Shirley"⟩] == some (.disagreement 1 2)
#guard drawing [⟨1, "Ada"⟩] == some (.unproposed 1)

end HistoryTests.Readers
