import QuorumKit.SegmentedLog.Journal

/-!
# Can Alice abandon a write when her deadline passes?

The host serializes admission with timeout and cancellation. Once it
admits the call, it can still save the record after Alice stops waiting.
The durable result lives in the journal, outside this waiter.
-/

namespace QuorumKit.SegmentedLog

inductive Answer where
  | refused
  | unknown
  | applied (position : Address)
  deriving DecidableEq, Repr

inductive AppendWait where
  | queued
  | admitted
  | done (answer : Answer)
  deriving DecidableEq, Repr

namespace AppendWait

/-- Schedule `admission` only when the leader can issue the frame.
`stop` covers cancellation, a deadline or a failed disk operation. -/
inductive Event (Value : Type) where
  | idle
  | admission
  | result (image : Journal Value)
  | stop
  deriving DecidableEq, Repr

/-- The host checks the current assignment before reading a saved result.
A missing entry leaves the call waiting for either a save or the deadline. -/
def step {Value : Type} [DecidableEq Value] (key : Nat) (payload : Value) (state : AppendWait) :
    Event Value → AppendWait
  | .idle => state
  | .admission => if state = .queued then .admitted else state
  | .result image =>
    match state, retry image.results (some key) payload with
    | .admitted, .committed position => .done (.applied position)
    | _, _ => state
  | .stop => match state with
    | .queued => .done .refused
    | .admitted => .done .unknown
    | .done _ => state

end AppendWait
end QuorumKit.SegmentedLog
