import QuorumKit.SegmentedLog.History.Journal

/-!
# Can a delayed frame take the next position after a roll?

Queue two records before either commits. Lose one replica's unsaved tail
and catch it up. After the roll, try to use the old writer's next frame
at exactly the offset where the new writer should start.
-/

namespace HistoryTests.AppendJournal
open QuorumKit.SegmentedLog

private abbrev Item := AppendRecord (List UInt8)
private def first : Segment := ⟨7, 0, 1, 0, 1, [1, 2]⟩
private def second := first.successor 2 2 [2, 3]
private def start : Journal (List UInt8) := ⟨first, first, []⟩

private def save : Option (Journal (List UInt8) × Entry Item) := do
  let leader : Writer first Item := {}
  let (one, a) ← start.issue leader 1 41 [0, 41]
  guard ((start.issue one 1 41 [99]).isNone)
  let (two, b) ← start.issue one 1 42 [42, 0, 255]

  let disk : Disk first 1 Item := {}
  let replica : Disk first 2 Item := {}
  let primary ← (← disk.stage 1 a).stage 1 b
  let queued ← (← replica.stage 1 a).stage 1 b
  let short := (queued.flushBatch 1).recover
  let heard := ((two.hear primary.flush.ack).hear primary.flush.ack).hear short.ack

  -- A second ACK from the writer cannot cover the missing tail. Even
  -- after catch-up, applying record two before record one would leave a gap.
  guard ((start.commit heard 1).isNone)
  let complete ← short.stage 1 b
  let all := heard.hear complete.flush.ack
  guard ((start.commit all 1).isNone)
  let (prior, _) ← start.commit all 0
  let (saved, item) ← prior.commit all 1
  guard (item = b.record ∧ item.position = ⟨7, 1⟩)
  guard ((saved.commit all 1).isNone)

  let intent := (Entry.active : Entry Item).apply first first .stop
  let (_, report) ← complete.freeze first
  let closed := intent.apply first first (.publish [report])
  guard ((saved.roll first closed).isNone)
  return (saved, closed.apply first first (.roll second.writer second.copies))

private def recover : Option (Journal (List UInt8)) := do
  let (saved, decision) ← save
  guard ((saved.expire first decision).isNone)
  let moved ← saved.roll first decision
  guard ((moved.roll first decision).isNone)

  let old : Writer first Item := { issued := moved.live }
  guard ((moved.issue old 1 43 [99]).isNone)
  let leader : Writer second Item := {}
  guard ((moved.issue leader 2 42 [42, 0, 255]).isNone)
  let (_, frame) ← moved.issue leader 2 43 [43]
  guard (frame.record.position = ⟨7, 2⟩)

  let expired ← moved.expire first decision
  guard ((expired.expire first decision).isNone)
  guard (expired.live = [] ∧ expired.first = second)
  guard (retry expired.results (some 42) [42, 0, 254] = .conflict)
  guard (retry expired.results (some 42) [42, 0, 255] = .committed ⟨7, 1⟩)
  return expired

#guard save.isSome
#guard recover.isSome

-- Lose the reply for 42, recover the roll and commit 43. The reader's
-- cursor moves past 42. A retry still gets its saved position.
private def readAcrossRoll : Option Bool := do
  let (saved, decision) ← save
  let moved ← saved.roll first decision
  let leader : Writer second Item := {}
  let (sent, frame) ← moved.issue leader 2 43 [43]
  let a : Disk second 2 Item := {}
  let b : Disk second 3 Item := {}
  let left := (← a.stage 2 frame).flush
  let right := (← b.stage 2 frame).flush
  let heard := (sent.hear left.ack).hear right.ack
  let (committed, item) ← moved.commit heard 0
  guard (item.position = ⟨7, 2⟩)
  guard (moved.applyFrame second 0 frame.record = some committed)

  let old ← Page.sealed first decision saved.live
  let current ← Page.fresh second .active heard left
  let .records pair := read first [old, current] 1 2 | none
  guard (pair.map AppendRecord.request = [42, 43])
  let expired ← committed.expire first decision
  guard (read expired.first [current] 1 2 = .expired 2)
  guard (read expired.first [current] 2 1 = .records [item])
  return retry expired.results (some 42) [42, 0, 255] == .committed ⟨7, 1⟩

#guard readAcrossRoll == some true

-- A delayed message can carry the right number and offset with a
-- different successor. Never move the log start to that assignment.
private def staleLink (change : Segment → Segment) : Option Bool := do
  let (saved, decision) ← save
  let moved ← saved.roll first decision
  let .sealed records (some next) := decision | none
  return (moved.expire first (.sealed records (some (change next)))).isNone

#guard staleLink (fun s => { s with generation := 2 }) == some true
#guard staleLink (fun s => { s with writer := 3 }) == some true
#guard staleLink (fun s => { s with copies := [2, 2] }) == some true

end HistoryTests.AppendJournal
