import SwimDesk

/-!
# Which timer did the front desk miss?

Keep the detector, original timer tokens and datagram bytes in Lean.
The native clock needs the next wake time, the eligible peers and a way
to deliver each event. A paused desk can wake with several timers due.
-/

namespace SwimDesk.Native

@[export swim_trial_open]
def create (node room policy : UInt64) : Except String Desk := do
  let some rule := [Policy.basic, .pace, .confirm, .buddy][policy.toNat]?
    | throw "Unknown probe policy"
  start node.toNat room.toNat rule

/-- The clock runs through 120 ms. No timer can be mistaken for this
sentinel since we check for unfinished work at the end of the run. -/
@[export swim_trial_due]
def due (desk : Desk) : UInt64 :=
  let times := desk.detector.peer.timer.toList.map (·.due) ++
    desk.detector.alarms.map (·.due) ++ desk.pace.reminders.map (·.due)

  (times.foldl min 121).toUInt64

/-- Give the pending probe first turn. Its miss can change an alarm
already on the queue. Read the current set again after every step. -/
@[export swim_trial_timeout]
def timeout (desk : Desk) (tick : UInt64) : Except String Step := do
  let now := tick.toNat
  if let some timer := desk.detector.peer.timer then
    if timer.due ≤ now then return ← desk.timeout now timer

  if let some alarm := desk.detector.alarms.find? (·.due ≤ now) then
    return ← desk.expire now alarm

  let step := desk.remind now
  if step.send.isEmpty then throw "Timer fired before its deadline"
  return step

@[export swim_trial_receive]
def receive (desk : Desk) (now number sender : UInt64) (payload : Payload) : Except String Step :=
  desk.receive now.toNat number.toNat sender.toNat payload

/-- The host rotates the sample before checking which peers can answer. -/
@[export swim_trial_eligible]
def eligible (desk : Desk) (now peer : UInt64) : Bool :=
  desk.pace.nextProbe ≤ now.toNat && (desk.detector.target peer.toNat).isSome

@[export swim_trial_probe]
def probe (desk : Desk) (now subject helper : UInt64) : Except String Step :=
  -- Four desks have IDs 0 through 3. A helper ID of 4 means no helper.
  desk.probe now.toNat (subject.toNat :: if helper == 4 then [] else [helper.toNat])

@[export swim_trial_idle]
def idle (desk : Desk) : Bool := desk.idle

end SwimDesk.Native
