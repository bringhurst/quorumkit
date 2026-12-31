import QuorumKit.HistoryChecks.Proofs.Observations
import QuorumKit.HistoryChecks.Proofs.Seal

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

private def firstCommit : List Row := [⟨2, "call", [10, 1, 41, 255]⟩, ⟨3, "issue", [0, 1, 1, 0]⟩,
  ⟨4, "flush", [0, 1, 1, 41, 255]⟩, ⟨5, "ack", [0, 1, 1]⟩, ⟨6, "commit", [0, 1]⟩]

-- Stop replay as soon as the result reaches disk. Resume with a lost
-- reply and check the retry against the original position and bytes.
private def resume : Bool := Id.run do
  let initial : QuorumKit.HistoryChecks.AppendTrace.State := { log := 7, active := ⟨0, 1, 1, [1], 0⟩ }
  let .ok cut := replay initial (firstCommit ++ [⟨7, "save", [41, 7, 0]⟩]) | return false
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

namespace Cuts
open QuorumKit.HistoryChecks.AppendTrace
open QuorumKit.Specification

-- Lose a reply, retry on a different stream and read the original byte.
-- Stop just after the barrier. The proof checks the slice against row 13.
-- The final conflict check still sees the entire recording.
private def item : Item := ⟨41, 0, [255]⟩
private def committed : State where
  log := 7
  active := ⟨0, 1, 1, [1], 0⟩
  sequences := [(10, 1)]
  phase := .committed item

private def stored : State := { committed with records := [item], phase := .delivery item }
private def lost : State := { stored with phase := .idle }
private def reading : State := { stored with sequences := [(11, 1), (10, 1)], phase := .barrier }

private def retry : List Row := [⟨8, "lost", [41]⟩, ⟨9, "call", [11, 1, 41, 255]⟩,
  ⟨10, "reply", [41, 7, 0]⟩, ⟨11, "barrier", [0, 1]⟩]
private def rest : List Row := [⟨12, "fresh", [7, 0, 2, 1]⟩, ⟨13, "record", [0, 41, 255]⟩]

-- At the first cut Alice lost the reply. The next accepted reply
-- on stream 11 must name log 7, offset 0, even if the stream is new.
example {bytes : List Nat} {log offset : Nat} {waiting done : State}
    (again : step lost "call" (11 :: 1 :: 41 :: bytes) = .ok waiting)
    (heard : step waiting "reply" [41, log, offset] = .ok done) :
    bytes = [255] ∧ log = 7 ∧ offset = 0 := by
  have first := guarantee (generation := 1) (writer := 1) (copies := [1]) (before := firstCommit)
    (middle := retry.take 1) (rest := retry.drop 1 ++ rest) (line := 7) (args := [41, 7, 0]) (s := committed)
    (item := item) (log := 7) (t := stored) (u := lost) rfl rfl rfl rfl rfl
  simpa [item] using retry_reply first rfl again heard

private theorem answer : AppendGuarantee ⟨41, ⟨7, 0⟩⟩ [255] (view stored) (view reading) := by
  exact guarantee (generation := 1) (writer := 1) (copies := [1]) (before := firstCommit)
    (middle := retry) (rest := rest) (line := 7) (args := [41, 7, 0]) (s := committed)
    (item := item) (log := 7) (t := stored) (u := reading) rfl rfl rfl rfl rfl

example : (view reading).lookup 41 [255] = some ⟨7, 0⟩ :=
  (answer.retry _ _).mpr ⟨rfl, rfl⟩

example {page : List (List Nat)} (ok : (view reading).reads 0 2 page) : page[0]? = some [255] :=
  answer.read 0 2 _ ok 0 (by decide) rfl

example : (view reading).reads 0 2 [[255]] := by
  exact ⟨[(13, item)], { reading with phase := .reading [item] }, { reading with phase := .idle },
    rfl, rfl, rfl, rfl⟩

end Cuts

namespace Seal
open QuorumKit.HistoryChecks.AppendTrace

-- Save one fence. Lose the first report, then ask the same disk to
-- report again. Only the last report can justify this seal.
private def assignment : Assignment := ⟨0, 1, 1, [1], 0⟩
private def closing : Move where
  operation := 8
  target := ⟨1, 1, 2, [2], 1⟩
  fences := [1]

private def recovered : State where
  log := 7
  active := assignment
  records := [⟨41, 0, [255]⟩]
  sequences := [(10, 1)]
  phase := .moving closing

private def rows := firstCommit ++ [⟨7, "save", [41, 7, 0]⟩, ⟨8, "lost", [41]⟩,
  ⟨9, "intent", [8, 0, 1, 2, 2]⟩, ⟨10, "fence", [8, 0, 1, 1]⟩, ⟨11, "report", [8, 0, 1, 1]⟩,
  ⟨12, "crash", [8]⟩, ⟨13, "recover", [8]⟩]

example : replay { log := 7, active := assignment } rows = .ok recovered := rfl
example : step recovered "seal" [8, 0, 1] = .error "seal without a current report" := rfl

private def freshRows := rows ++ [⟨14, "report", [8, 0, 1, 1]⟩]
private def reported : Move := { closing with reports := [1] }
private def ready : State := { recovered with phase := .moving reported }

example : CurrentReport freshRows 8 0 1 1 := by
  have witness := seal_source (s := ready) (m := reported) (a := assignment) (log := 7)
    (rows := freshRows) (op := 8) (segment := 0) (count := 1)
    (t := { ready with phase := .moving { reported with sealed := true } }) rfl rfl rfl
  obtain ⟨id, assigned, source⟩ := witness.2.2.2.1
  obtain rfl := List.mem_singleton.mp assigned
  exact source

end Seal

-- Keep the source numbering. Even a missing old ACK that the writer
-- ignored must leave a hole before the checker can use a later read.
private def everyGap (lines : List String) : Bool :=
  check (tape lines) == .pass && (List.range lines.length).all fun i =>
    check (tape (lines.eraseIdx i)) == .missing (i + 1)

private def correction := saved ++ ["12 reply 41 7 0", "13 intent 8 0 1 2 2 3",
  "14 fence 8 0 1 1", "15 report 8 0 1 1", "16 crash 8", "17 recover 8", "18 report 8 0 1 1",
  "19 seal 8 0 1", "20 link 8 1 1 1 2 2 3", "21 activate 1 2", "22 stale-ack 0 1 1",
  "23 refuse 0 1 1 1", "24 barrier 1 0", "25 fresh 7 0 1 1", "26 record 0 41 0 255",
  "27 expire 0 1", "28 expired 7 0 1", "29 end"]

#guard everyGap correction
#guard everyGap (move ++ ["6 accept 1042 9 3 1", "7 end"])
#guard check (tape (correction.set 25 "26 record 0 41 0 254")) == .conflict 26 "record disagrees"
#guard check (tape (correction.set 17 "18 seal 8 0 1")) == .conflict 18 "seal without a current report"

end HistoryTests.Recording
