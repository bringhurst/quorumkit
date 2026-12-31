import QuorumKit.SegmentedLog.Directory
import QuorumKit.SegmentedLog.Requests
import QuorumKit.SegmentedLog.Stream

/-!
# Did the new connection cost Bob a second fee?

Close the segment while Bob waits for a lost reply. Reopen the saved
requests and try his request again. Then send the sealed data to a slow
disk and compare two window rules on the same flush schedule.
-/

open QuorumKit.SegmentedLog
open QuorumKit.SegmentedLog.Stream

private def reconnect : IO Unit := do
  let segment : Segment := ⟨1, 7, 2, 24, 1, [1, 2, 3]⟩
  let charge : AppendRecord String := ⟨42, "Steve", segment.address 0⟩
  let some snapshot := record [] charge | throw (IO.userError "record")

  let intent := (Entry.active : Entry (AppendRecord String)).apply segment segment .stop
  let reports := segment.copies.map fun copy => Report.mk segment copy [charge]
  let decision := intent.apply segment segment (.publish reports)
  let some records := decision.readSeal snapshot | throw (IO.userError "seal")

  let .committed original := retry records (some 42) "Steve" | throw (IO.userError "retry")
  let .unknown := retry records none "Steve" | throw (IO.userError "missing ID")
  IO.println s!"request 42: segment {original.segment}, offset {original.offset}, charges {records.length}"
  IO.println "new connection without a request ID: unknown"

private def transfer (adaptive : Bool) : IO Unit := do
  let feed : Feed := ⟨⟨8, 2⟩, List.replicate 24 [41, 42, 43]⟩
  let mut width := 2
  let mut flow : Flow := { edge := ⟨width, 3 * width⟩ }
  let mut backlog := 0

  for tick in [1:41] do
    -- Fill both grants. A blocked send leaves the cursor in place.
    for _ in [0:feed.records.length] do
      let sent := flow.step feed .send
      if sent.sent == flow.sent then break
      flow := sent.step feed (.receive feed.id flow.sent feed.records[flow.sent]!)

    backlog := max backlog (flow.received - flow.durable)
    if tick % 4 == 3 then continue
    flow := flow.step feed .flush

    if adaptive then
      width := if tick % 4 == 0 then max 1 (width / 2) else min 6 (width + 1)

    flow := flow.step feed (.ack feed.id flow.durable ⟨width, 3 * width⟩)
    if flow.acknowledged == feed.records.length then
      let kind := if adaptive then "adaptive" else "fixed"
      IO.println s!"{kind}: {tick} ticks, {feed.bytes flow.durable} bytes, peak backlog {backlog}"
      return

  throw (IO.userError "repair did not drain")

/-- The source exempts client version 1 from rejection at the limit.
Its stream still takes up a slot when a version 2 client asks. -/
private def policy : IO Unit := do
  let limit := 1
  let mut live : List (Nat × Stream.Id) := []
  IO.println s!"policy A {limit} 2"

  for (connection, version, stream) in [(7, 2, 10), (7, 1, 11), (8, 2, 12)] do
    let capacity := if version < 2 then live.length + 1 else limit
    let request : Stream.Id := ⟨stream, 1⟩
    let answer := openStream capacity true (live.map Prod.snd) request
    IO.println s!"request A {connection} {stream} {version} present"

    match answer with
    | .ok _ =>
      live := (connection, request) :: live
      IO.println s!"accept A {stream}"
    | .error .busy => IO.println s!"busy A {stream}"
    | .error _ => throw (IO.userError "unexpected refusal")

  live := live.filter (·.1 != 7)
  IO.println "disconnect A 7"
  IO.println "request A 8 12 2 present"
  let .ok _ := openStream limit true (live.map Prod.snd) ⟨12, 1⟩
    | throw (IO.userError "still busy")
  IO.println "accept A 12"
  IO.println "close A 12"

def main (args : List String) : IO Unit := do
  if args == ["--policy"] then return ← policy
  reconnect
  transfer false
  transfer true
