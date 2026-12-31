import QuorumKit.HistoryChecks.Proofs.AppendTrace

/-!
# What can a reader check with no replicas running?

Try a repeated ACK, a retry after a lost reply and two conflicting grants.
Deleting a numbered observation leaves an incomplete recording even when
the missing line was the only evidence of the error.
-/

namespace HistoryTests.Recording
open QuorumKit.HistoryChecks.Recording

private def tape (lines : List String) := String.intercalate "\n" (lines ++ [""])

private def before := ["1 open 7 0 1 1 1 2", "2 call 10 1 41 0 255", "3 issue 0 1 1 0",
  "4 flush 0 1 1 41 0 255", "5 ack 0 1 1", "6 flush 0 2 1 41 0 255"]
private def after := ["8 commit 0 1", "9 save 41 7 0", "10 lost 41", "11 call 11 1 41 0 255"]
private def saved := before ++ ["7 ack 0 2 1"] ++ after

#guard check (tape (before ++ after)) == .missing 7
#guard check (tape (before ++ ["7 ack 0 1 1"] ++ after ++ ["12 end"])) == .conflict 8 "missing ACK from replica 2"
#guard check (tape (saved ++ ["12 reply 41 7 0"])) == .missing 13
#guard check (tape (saved ++ ["12 reply 41 7 0", "13 end"])) == .pass
#guard check (tape (saved ++ ["12 reply 41 7 1", "13 end"])) == .conflict 12 "reply changed position"
#guard check (tape (saved ++ ["12 end"])) == .conflict 12 "unfinished operation"

-- Stop replay as soon as the result reaches disk. Resume with a lost
-- reply and check the retry against the original position and bytes.
private def resume : Bool := Id.run do
  let initial : QuorumKit.HistoryChecks.AppendTrace.State := { log := 7, active := ⟨0, 1, 1, [1], 0⟩ }
  let start := [Row.mk 2 "call" [10, 1, 41, 255], ⟨3, "issue", [0, 1, 1, 0]⟩,
    ⟨4, "flush", [0, 1, 1, 41, 255]⟩, ⟨5, "ack", [0, 1, 1]⟩, ⟨6, "commit", [0, 1]⟩, ⟨7, "save", [41, 7, 0]⟩]
  let .ok cut := replay initial start | return false
  let .ok retry := replay cut [⟨8, "lost", [41]⟩, ⟨9, "call", [11, 1, 41, 255]⟩] | return false

  let .error (10, "reply changed position") := replay retry [⟨10, "reply", [41, 7, 1]⟩] | return false
  let .ok done := replay retry [⟨10, "reply", [41, 7, 0]⟩] | return false
  return done.records == [⟨41, 0, [255]⟩]

#guard resume

-- Crossing an empty segment advances the segment number and leaves the
-- consumer offset alone. A delayed trim cannot expire that segment twice.
private def empty := ["1 open 7 0 1 1 1", "2 intent 8 0 1 2 2", "3 fence 8 0 1 0", "4 report 8 0 1 0",
  "5 seal 8 0 0", "6 link 8 0 1 1 2 2", "7 activate 1 2", "8 expire 0 0"]
#guard check (tape (empty ++ ["9 barrier 1 0", "10 fresh 7 0 2 0", "11 end"])) == .pass
#guard check (tape (empty ++ ["9 expire 0 0", "10 end"])) == .conflict 9 "no closed segment"

-- The original owner had term 90. The new group starts at term one.
private def move := ["1 owners", "2 grant 1042 7 2 90", "3 retire 8 1042 7 2 90 9 3 1",
  "4 publish 8 1042 7 2 90 9 3 1", "5 activate 8 1042 7 2 90 9 3 1"]
#guard check (tape (move ++ ["6 accept 1042 9 3 1", "7 end"])) == .pass
#guard check (tape (move ++ ["6 accept 1042 7 2 90", "7 end"])) == .conflict 6 "write without authority"
#guard check (tape ["1 owners", "2 grant 1042 7 2 90", "3 grant 1042 9 3 1", "4 end"]) == .conflict 3 "two writers"
#guard check (tape ["1 owners", "2 grant 1042 7 2 90", "3 activate 8 1042 7 2 90 9 3 1", "4 end"]) ==
  .conflict 3 "handoff out of order"

#guard check "" == .missing 1
#guard check "1 owners\n2 end" == .pass
#guard check "1 owners\n2 end\n3 end" == .malformed 3
#guard check "1 owners\n1 end" == .malformed 2
#guard check "1 open 7 0 1 1 -1\n2 end" == .malformed 1
#guard check "1 open 7 0 1 1 1 1\n2 end" == .conflict 1 "invalid assignment"
#guard check "1 open 7 0 1 1 1\n2 call 10 1 41 256\n3 end" == .conflict 2 "invalid byte"

end HistoryTests.Recording
