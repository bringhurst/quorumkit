import QuorumKit.HistoryChecks.Proofs.AppendResults
import QuorumKit.HistoryChecks.ReplicatedLog
import QuorumKit.SegmentedLog.History.AppendResults

/-!
# Can a late save hide an early commit?

Give the three readers the same final log each time. Move C's last ACK
past the commit of record seven. Lose the recording of that ACK in a
third run. Only the operator can tell the three runs apart.
-/

namespace HistoryTests.AppendResults
open QuorumKit.HistoryChecks AppendResults

private def stream : Stream := ⟨17, 9⟩
private def caughtUp : Ack := ⟨stream, 3, 7⟩
private def early : Issue :=
  ⟨stream, [1, 2, 3], 6, [⟨stream, 1, 7⟩, ⟨stream, 2, 7⟩, ⟨stream, 3, 6⟩], false⟩

private def run (atIssue : Issue) (later : List Ack) : Result × Option ReplicatedLog.Conflict :=
  let final := { atIssue with received := atIssue.received ++ later }
  let readings := final.copies.map fun copy =>
    ReplicatedLog.Reading.mk copy (List.range (final.durable copy))
  (checkIssue atIssue, ReplicatedLog.check readings)

#guard run { early with received := caughtUp :: early.received } [] == (.pass, none)
#guard run early [caughtUp] == (.behind 3 6, none)
#guard run { early with gap := true } [caughtUp] == (.missing, none)
#guard checkIssue { early with copies := [] } == .malformed
#guard checkIssue { early with copies := [1, 1, 2] } == .malformed

-- A duplicate from A and a report from yesterday's writer leave C short.
private def stale : Ack := { caughtUp with stream.generation := 8 }
#guard checkIssue { early with received := stale :: ⟨stream, 1, 7⟩ :: early.received } == .behind 3 6

-- Seal with C alone before it catches up. Then change only the bytes.
#guard !checkSeal early.offset 6
#guard checkSeal early.offset 7
#guard checkRead early.offset 6 (List.range 6) == none
#guard checkRead early.offset 6 (List.range 7) == some true
#guard checkRead early.offset 6 (List.range 6 ++ [9]) == some false

private def bob : RecordedAppend (Nat × Nat) String := ⟨2, (17, 6), "Gale"⟩
#guard (conflict [bob, bob]).isNone
#guard (conflict [bob, { bob with position := (18, 0) }]).isSome
#guard (conflict [bob, { bob with request := 3 }]).isSome
#guard (conflict [bob, { bob with value := "Steve" }]).isSome

end HistoryTests.AppendResults
