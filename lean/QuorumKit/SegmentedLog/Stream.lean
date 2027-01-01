/-!
# Can the third record still arrive?

C grants three records and nine bytes. The first two records take six
bytes. C flushes one and asks for a window of one. The third record
may already be on the wire. Keep both right edges of the old grant.

This is one sender and one repair disk. A stream names a fixed prefix
of a sealed segment. Positions count records from zero. The sender can
resend any frame below `sent`. The disk can repeat its last ACK.
-/

namespace QuorumKit.SegmentedLog.Stream

structure Id where
  number : Nat
  generation : Nat
  deriving DecidableEq, Repr

structure Window where
  records : Nat
  bytes : Nat
  deriving DecidableEq, Repr

structure Feed where
  id : Id
  records : List (List UInt8)
  deriving DecidableEq, Repr

/-- The exclusive byte offset after `count` complete records. -/
def Feed.bytes (feed : Feed) (count : Nat) : Nat :=
  ((feed.records.take count).map List.length).sum

structure Flow where
  sent : Nat := 0
  received : Nat := 0
  durable : Nat := 0
  acknowledged : Nat := 0
  committed : Nat := 0
  edge : Window
  deriving DecidableEq, Repr

/-- Pending payload on the repair disk. Count the complete records after
its last flush, including empty ones. A lost ACK adds no disk backlog. -/
def Flow.unflushed (flow : Flow) (feed : Feed) : Window :=
  ⟨flow.received - flow.durable, feed.bytes flow.received - feed.bytes flow.durable⟩

inductive Event where
  | send
  | receive (stream : Id) (sequence : Nat) (body : List UInt8)
  | flush
  | restart
  | ack (stream : Id) (count : Nat) (window : Window)
  | commit (through : Nat)
  deriving DecidableEq, Repr

/-- Replenish the window from the last flush. Repeating a grant never
adds the same credit twice. -/
def Window.extend (edge : Window) (feed : Feed) (flushed : Nat) (window : Window) : Window :=
  { records := max edge.records (flushed + window.records)
    bytes := max edge.bytes (feed.bytes flushed + window.bytes) }

/-- Use the authenticated stream ID and the sequence number together.
A gap, bad body or duplicate leaves the disk at the same position. -/
def Flow.step (flow : Flow) (feed : Feed) : Event → Flow
  | .send =>
    let next := flow.sent + 1
    if next ≤ feed.records.length ∧ next ≤ flow.edge.records ∧ feed.bytes next ≤ flow.edge.bytes then
      { flow with sent := next }
    else flow

  | .receive stream sequence body =>
    if stream = feed.id ∧ sequence = flow.received ∧ sequence < flow.sent ∧
        feed.records[sequence]? = some body then
      { flow with received := sequence + 1 }
    else flow

  | .flush => { flow with durable := flow.received }
  | .restart => { flow with received := flow.durable }

  | .ack stream count window =>
    if stream = feed.id ∧ flow.acknowledged ≤ count ∧ count ≤ flow.durable then
      { flow with acknowledged := count, edge := flow.edge.extend feed count window }
    else flow

  -- The metadata service confirms how much of the copy it published.
  | .commit through =>
    if flow.committed < through ∧ through ≤ flow.acknowledged then
      { flow with committed := through }
    else flow

inductive Refusal where
  | missing | busy | duplicate
  deriving DecidableEq, Repr

/-- A source charges each live stream once, including a stalled one. -/
def openStream (limit : Nat) (present : Bool) (active : List Id) (stream : Id) :
    Except Refusal (List Id) :=
  if !present then .error .missing
  else if stream ∈ active then .error .duplicate
  else if limit ≤ active.length then .error .busy
  else .ok (stream :: active)

end QuorumKit.SegmentedLog.Stream
