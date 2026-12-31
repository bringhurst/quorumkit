import QuorumKit.HistoryChecks.AppendResults

/-!
# Did a retry change the bytes or the position of a committed append?

Check a recording from one log, starting at offset zero. This recorder
serializes client calls and metadata changes. Disk completions and ACKs
can arrive in any order within an append. A number on each observation
lets the reader distinguish a missing line from a recorded bad decision.

The recorder must identify the sender, the durable completion and the
metadata commits. A trace alone cannot establish those facts about a host.
-/

namespace QuorumKit.HistoryChecks.AppendTrace
open AppendResults

abbrev Item := RecordedAppend Nat (List Nat)

/-- `start` is an absolute offset. Disk and ACK counts start at zero on
opening each segment. A count excludes the record at that index. -/
structure Assignment where
  number : Nat
  generation : Nat
  writer : Nat
  copies : List Nat
  start : Nat
  deriving DecidableEq, Repr

def Assignment.valid (a : Assignment) : Bool := decide (a.writer ∈ a.copies ∧ a.copies.Nodup)
def Assignment.stream (a : Assignment) : Stream := ⟨a.number, a.generation⟩

structure Closed where
  source : Assignment
  stop : Nat
  fences : List Nat

/-- The intent and fences survive a crash. Reports in the inbox do not. -/
structure Move where
  operation : Nat
  target : Assignment
  fences : List Nat := []
  reports : List Nat := []
  down : Bool := false
  sealed : Bool := false
  linked : Bool := false

structure Batch where
  item : Item
  flushed : List Nat := []
  heard : List Ack := []

inductive Phase where
  | idle
  | requested (item : Item)
  | writing (batch : Batch)
  | committed (item : Item)
  | delivery (item : Item)
  | moving (move : Move)
  | barrier
  | reading (remaining : List Item)

structure State where
  log : Nat
  active : Assignment
  start : Nat := 0
  oldest : Nat := 0
  records : List Item := []
  closed : List Closed := []
  sequences : List (Nat × Nat) := []
  phase : Phase := .idle

/-- Stop at the first inconsistent field on this line. -/
def require (ok : Bool) (problem : String) : Except String Unit :=
  if ok then .ok () else .error problem

/-- Each stream starts at sequence one. Request IDs outlive streams,
leader changes and expiration of the old records. -/
def call (s : State) (stream sequence key : Nat) (bytes : List Nat) : Except String State := do
  let prior := (s.sequences.lookup stream).getD 0
  require (sequence == prior + 1) "stream sequence"
  require (bytes.all (· < 256)) "invalid byte"

  let phase ← match s.records.find? (·.request == key) with
    | some saved => do
      require (saved.value == bytes) "request changed bytes"
      pure (.delivery saved)
    | none => pure (.requested ⟨key, s.records.length, bytes⟩)
  return { s with phase, sequences := (stream, sequence) :: s.sequences }

/-- The count includes this pending record. Every copy must cover it. -/
def evidence (s : State) (batch : Batch) : Issue :=
  ⟨s.active.stream, s.active.copies, s.records.length - s.active.start, batch.heard, false⟩

def commit (s : State) (batch : Batch) (number count : Nat) : Except String State :=
  if number ≠ s.active.number ∨ count ≠ (evidence s batch).offset + 1 then .error "commit position"
  else match checkIssue (evidence s batch) with
    | .pass => .ok { s with phase := .committed batch.item }
    | .behind peer _ => .error s!"missing ACK from replica {peer}"
    | _ => .error "invalid assignment"

def replicate (s : State) (batch : Batch) (kind : String) (args : List Nat) : Except String State := do
  let a := s.active
  let count := s.records.length - a.start + 1
  match kind, args with
  | "flush", number :: peer :: saved :: key :: bytes =>
    require (number == a.number && a.copies.contains peer && saved == count) "flush position"
    require (key == batch.item.request && bytes == batch.item.value) "flush changed bytes"
    return { s with phase := .writing { batch with flushed := peer :: batch.flushed } }
  | "ack", [number, peer, saved] =>
    require (number == a.number && saved == count && batch.flushed.contains peer) "ACK without flush"
    let heard := Ack.mk a.stream peer saved :: batch.heard
    return { s with phase := .writing { batch with heard } }
  | "commit", [number, committed] => commit s batch number committed
  | _, _ => throw "expected flush, ack or commit"

/-- Compare both the idempotency key and the absolute log position.
An old request finds its answer in `call` and never takes this path. -/
def save (s : State) (item : Item) (args : List Nat) : Except String State := do
  require (args == [item.request, s.log, item.position] && item.position == s.records.length) "saved position"
  return { s with records := s.records ++ [item], phase := .delivery item }

/-- Freeze the next segment's first offset when the intent commits. -/
def beginMove (s : State) (op number generation writer : Nat) (copies : List Nat) : Except String State := do
  let target : Assignment := ⟨number + 1, generation, writer, copies, s.records.length⟩
  require (number == s.active.number && generation == s.active.generation && target.valid) "seal intent"
  return { s with phase := .moving { operation := op, target } }

/-- This trace format closes a fully committed segment. A report names
one replica whose data and fence both survived the last restart. -/
def move (s : State) (m : Move) (kind : String) (args : List Nat) : Except String State := do
  let a := s.active
  let count := s.records.length - a.start
  let update := fun state => { s with phase := Phase.moving state }
  if m.down then
    require (kind == "recover" && args == [m.operation]) "coordinator did not recover the intent"
    return update { m with down := false }

  match kind, args with
  | "crash", [op] =>
    require (op == m.operation) "wrong operation"
    return update { m with reports := [], down := true }
  | "fence", [op, number, peer, length] =>
    require (!m.sealed && op == m.operation && number == a.number && a.copies.contains peer &&
      length == count) "fence for another assignment"
    return update { m with fences := peer :: m.fences }
  | "report", [op, number, peer, length] =>
    require (!m.sealed && op == m.operation && number == a.number && m.fences.contains peer &&
      length == count) "report without fence"
    return update { m with reports := peer :: m.reports }
  | "seal", [op, number, length] =>
    require (!m.reports.isEmpty && !m.sealed && op == m.operation && number == a.number &&
      length == count) "seal without a current report"
    return update { m with sealed := true }
  | "link", op :: start :: number :: generation :: writer :: copies =>
    require (m.sealed && !m.linked && op == m.operation) "successor before seal"
    require (m.target == ⟨number, generation, writer, copies, start⟩) "changed successor"
    return update { m with linked := true }
  | "activate", [number, writer] =>
    require (m.linked && m.target.number == number && m.target.writer == writer) "writer before link"
    let closed := s.closed ++ [⟨a, s.records.length, m.fences⟩]
    return { s with phase := .idle, active := m.target, closed }
  | _, _ => throw "expected a roll step"

/-- Read exactly the records covered by the barrier and the requested
count. A caller can resume from the end and see an empty page. -/
def fresh (s : State) (log offset count size : Nat) : Except String State :=
  let expected := (s.records.drop offset).take count
  if log ≠ s.log ∨ offset < s.start ∨ s.records.length < offset then .error "read outside live log"
  else if expected.length ≠ size then .error "read length"
  else .ok { s with phase := if expected.isEmpty then .idle else .reading expected }

/-- Check an observation between client calls and metadata changes. -/
def idle (s : State) (kind : String) (args : List Nat) : Except String State := do
  match kind, args with
  | "call", stream :: sequence :: key :: bytes => call s stream sequence key bytes
  | "intent", op :: number :: epoch :: writer :: copies => beginMove s op number epoch writer copies
  | "stale-ack", [number, peer, count] =>
    require (s.closed.any fun old => old.source.number == number && old.source.copies.contains peer &&
      count ≤ old.stop - old.source.start) "unknown old ACK"
    return s
  | "refuse", [number, epoch, writer, peer] =>
    require (s.closed.any fun old => old.source.number == number && old.source.generation == epoch &&
      old.source.writer == writer && old.fences.contains peer) "unknown old writer or fence"
    return s
  | "barrier", [number, count] =>
    require (number == s.active.number && count + s.active.start == s.records.length) "stale barrier"
    return { s with phase := .barrier }
  | "expire", [number, start] =>
    -- Two consecutive empty segments have the same start offset.
    let some old := s.closed[s.oldest]? | throw "no closed segment"
    require (old.source.number == number && old.source.start == s.start && start == old.stop) "expired a gap"
    return { s with start, oldest := s.oldest + 1 }
  | "expired", [log, offset, start] =>
    require (log == s.log && offset < s.start && start == s.start) "wrong log start"
    return s
  | _, _ => throw "unexpected operation"

def step (s : State) (kind : String) (args : List Nat) : Except String State := do
  match s.phase with
  | .idle => idle s kind args
  | .requested item =>
    let a := s.active
    require (kind == "issue" && args == [a.number, a.generation, a.writer, item.position]) "stale route"
    return { s with phase := .writing { item } }
  | .writing batch => replicate s batch kind args
  | .committed item =>
    require (kind == "save") "expected a saved result"
    save s item args
  | .delivery item =>
    require ((kind == "lost" && args == [item.request]) ||
      (kind == "reply" && args == [item.request, s.log, item.position])) "reply changed position"
    return { s with phase := .idle }
  | .moving m => move s m kind args
  | .barrier =>
    let [log, offset, count, size] := args | throw "expected read arguments"
    require (kind == "fresh") "expected a fresh read"
    fresh s log offset count size
  | .reading remaining =>
    let item :: rest := remaining | throw "read already complete"
    require (kind == "record" && args == item.position :: item.request :: item.value) "record disagrees"
    return { s with phase := if rest.isEmpty then .idle else .reading rest }

/-- Check the full result table once after the last completed call.
No partially applied operation can pass as a complete recording. -/
def finish (s : State) : Except String Unit :=
  match s.phase with
  | .idle => if (conflict s.records).isNone then .ok () else .error "reused request or position"
  | _ => .error "unfinished operation"

end QuorumKit.HistoryChecks.AppendTrace
