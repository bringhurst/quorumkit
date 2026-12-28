import QuorumKit.SegmentedLog.Stream

/-!
# How far can C fall behind?

Each cursor names a prefix of the same immutable feed. A crash can
shorten the received prefix down to the last flush. It leaves every
acknowledged record intact and every frame already sent within credit.
-/

namespace QuorumKit.SegmentedLog.Stream

variable {feed : Feed} {flow : Flow}

structure Safe (feed : Feed) (flow : Flow) : Prop where
  published : flow.committed ≤ flow.acknowledged
  saved : flow.acknowledged ≤ flow.durable
  staged : flow.durable ≤ flow.received
  delivered : flow.received ≤ flow.sent
  available : flow.sent ≤ feed.records.length
  records : flow.sent ≤ flow.edge.records
  bytes : feed.bytes flow.sent ≤ flow.edge.bytes

theorem start (window : Window) : Safe feed { edge := window } := by
  constructor <;> simp [Feed.bytes]

/-- Only a send extends the charged prefix. An ACK can only move the
right edges out, even on a delayed or smaller window. -/
theorem Safe.step (safe : Safe feed flow) (event : Event) : Safe feed (flow.step feed event) := by
  obtain ⟨published, saved, staged, delivered, available, records, bytes⟩ := safe
  cases event <;> simp only [Flow.step]
  all_goals try split
  all_goals constructor <;> (try simp only [Window.extend]) <;> omega

theorem Safe.replay (safe : Safe feed flow) (events : List Event) :
    Safe feed (events.foldl (fun state event => state.step feed event) flow) := by
  induction events generalizing flow with
  | nil => exact safe
  | cons event _ replayRest => exact replayRest (safe.step event)

theorem keep_credit (flow : Flow) (feed : Feed) (event : Event) :
    flow.edge.records ≤ (flow.step feed event).edge.records ∧
    flow.edge.bytes ≤ (flow.step feed event).edge.bytes := by
  cases event <;> simp only [Flow.step]
  all_goals try split
  all_goals simp [Window.extend, Nat.le_max_left]

/-- The sole step that stages bytes checks the next index and payload. -/
theorem in_order {stream : Id} {sequence : Nat} {body : List UInt8}
    (moved : (flow.step feed (.receive stream sequence body)).received ≠ flow.received) :
    stream = feed.id ∧ sequence = flow.received ∧ sequence < flow.sent ∧
      feed.records[sequence]? = some body := by
  simp only [Flow.step] at moved
  split at moved
  · assumption
  · contradiction

theorem admitted {limit : Nat} {present : Bool} {before after : List Id} {stream : Id}
    (opened : openStream limit present before stream = .ok after) :
    present ∧ stream ∉ before ∧ after = stream :: before ∧ after.length ≤ limit := by
  simp only [openStream] at opened
  split at opened <;> try contradiction
  split at opened <;> try contradiction
  split at opened <;> try contradiction
  cases opened
  simp_all
  omega

end QuorumKit.SegmentedLog.Stream
