import QuorumKit.SegmentedLog.History.Roll

/-!
# What does the new coordinator find after each crash?

Lose a report, lose the reply to a publication and repeat a link request.
Change one field of the plan on each retry. Only the original plan can
advance the metadata slot.
-/

namespace HistoryTests.Roll
open QuorumKit.SegmentedLog

private def source : Segment := ⟨7, 4, 9, 24, 1, [1, 2, 3]⟩
private def plan : Plan := ⟨8, source, 2, [2, 3, 4]⟩
private def successor := source.successor 1 2 [2, 3, 4]
private def disk : Disk source 3 UInt8 := { saved := [42] }

private def replay : Option (Roll UInt8) := do
  let intent ← Roll.reserve source none plan
  guard (intent.resume = some .fence)
  guard (intent.link plan = intent)
  guard (intent.publish plan [] = intent)

  -- A crash before sync leaves the old disk free to append. After
  -- sync, the new coordinator can ask that disk for its report again.
  let (closed, lost) ← intent.fence disk
  let frame := Frame.mk source 1 (43 : UInt8)
  guard ((disk.recover.stage 1 frame).isSome)
  guard ((closed.recover.stage 1 frame).isNone)
  let restarted ← Roll.reserve source (some intent) plan
  let (_, reply) ← restarted.fence closed.recover
  guard (reply = lost)

  let published := restarted.publish plan [reply]
  guard (published.resume = some .publishLink)
  guard (published.publish plan [reply] = published)
  guard ((published.fence disk).isNone)
  let saved ← Roll.reserve source (some published) plan

  for stale in [{ plan with operation := 7 }, { plan with writer := 4 },
      { plan with copies := [1, 2, 3] }, { plan with source.generation := 8 }] do
    guard ((Roll.reserve source (some intent) stale).isNone)
    guard (intent.publish stale [reply] = intent)
    guard (saved.link stale = saved)

  let finished := saved.link plan
  guard (finished.resume = some (.done successor))
  guard (finished.link plan = finished)
  guard (finished.publish plan [{ reply with records := [] }] = finished)
  Roll.reserve source (some finished) plan

#guard replay.map (·.entry) == some (.sealed [42] (some successor))
#guard (Roll.reserve (Value := UInt8) { source with generation := 10 } none plan).isNone
#guard (Roll.reserve (Value := UInt8) source none { plan with copies := [2, 2] }).isNone

-- Two coordinators race. Disk 2 saved an extra record. Each report
-- alone can seal the segment. Lose the reply after the first seal or
-- after its link. The second coordinator must find the same successor.
private def compete (longer linked : Bool) : Option (Roll UInt8) := do
  let intent ← Roll.reserve source none plan
  let (_, short) ← intent.fence disk
  let full : Disk source 2 UInt8 := { saved := [42, 43] }
  let (_, long) ← intent.fence full
  let (first, second) := if longer then (long, short) else (short, long)
  let closed := intent.publish plan [first]
  let lost := if linked then closed.link plan else closed
  let recovered ← Roll.reserve source (some lost) plan
  let retry := recovered.publish plan [second]
  guard (retry = lost)
  return retry.link plan

#guard [false, true].all fun linked =>
  (compete false linked).map (·.entry) == some (.sealed [42] (some successor)) &&
  (compete true linked).map (·.entry) == some (.sealed [42, 43] (some (source.successor 2 2 [2, 3, 4])))

end HistoryTests.Roll
