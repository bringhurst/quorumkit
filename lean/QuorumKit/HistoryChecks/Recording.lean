import QuorumKit.HistoryChecks.AppendTrace
import QuorumKit.HistoryChecks.Ownership
import QuorumKit.HistoryChecks.Repair

/-!
# Which observation first disagrees with the recording?

One line holds a sequence number, an event name and unsigned decimal
fields. Number the observations at the source and post an `end` marker
only after draining the recorder. A missing observation makes the record
incomplete. The adapter never invents the data that would fill a gap.
-/

namespace QuorumKit.HistoryChecks.Recording

inductive Verdict where
  | pass
  | conflict (line : Nat) (reason : String)
  | missing (line : Nat)
  | malformed (line : Nat)
  deriving DecidableEq, Repr

structure Row where
  line : Nat
  kind : String
  args : List Nat

private def decode (line : Nat) (input : String) : Except Verdict Row := do
  let number :: kind :: fields := input.splitOn " " | throw (.malformed line)
  let some serial := number.toNat? | throw (.malformed line)
  if serial > line then throw (.missing line)
  if serial ≠ line || kind.isEmpty then throw (.malformed line)

  let some args := fields.mapM String.toNat? | throw (.malformed line)
  return ⟨line, kind, args⟩

/-- Check numbering before interpreting events. Even an omitted crash or
lost reply can leave an otherwise plausible sequence of observations. -/
private def rows (input : String) : Except Verdict (List Row) := do
  let mut result := []
  let mut next := 1
  let mut ended := false

  for text in (input.dropSuffix "\n").toString.splitOn "\n" do
    if ended then throw (.malformed next)
    let row ← decode next text
    if row.kind == "end" then
      if !row.args.isEmpty then throw (.malformed next)
      ended := true
    else
      result := row :: result
    next := next + 1

  if !ended then throw (.missing next)
  return result.reverse

/-- Replay a slice of the recording. Keep the state at the cut so a
checker can follow a saved result through later calls and rolls. -/
def replay (state : AppendTrace.State) (events : List Row) : Except (Nat × String) AppendTrace.State :=
  events.foldlM (fun current row =>
    match AppendTrace.step current row.kind row.args with
    | .ok next => .ok next
    | .error reason => .error (row.line, reason)) state

def appends (header : Row) (events : List Row) : Verdict := Id.run do
  let log :: 0 :: generation :: writer :: copies := header.args | return .malformed 1
  let active : AppendTrace.Assignment := ⟨0, generation, writer, copies, 0⟩
  unless active.valid do return .conflict 1 "invalid assignment"

  match replay { log, active } events with
  | .error (line, reason) => return .conflict line reason
  | .ok state =>
    match AppendTrace.finish state with
    | .ok _ => return .pass
    | .error reason => return .conflict (events.length + 2) reason

private def transfer (row : Row) : Option Ownership.Event := do
  let [op, key, a, before, term, b, after, next] := row.args | none
  let change : Ownership.Transfer := ⟨op, key, ⟨a, before, term⟩, ⟨b, after, next⟩⟩
  match row.kind with
  | "retire" => some (.retire change)
  | "publish" => some (.commit change)
  | "activate" => some (.activate change)
  | _ => none

/-- Grant rows describe the initial view. Closing an old grant, publishing
the new map and opening the successor are separate observations. -/
private def owners (rows : List Row) : Verdict := Id.run do
  let mut grants : List Ownership.Grant := []
  let mut events := []
  for row in rows do
    match row.kind, row.args with
    | "grant", [key, group, epoch, term] =>
      unless events.isEmpty do return .malformed row.line
      let grant := Ownership.Writer.mk group epoch term
      if grants.any (fun prior => prior.1 == key && prior.2 != grant) then
        return .conflict row.line "two writers"
      grants := (key, grant) :: grants
    | "accept", [key, group, epoch, term] =>
      events := Ownership.Event.accept key ⟨group, epoch, term⟩ :: events
    | _, _ =>
      let some event := transfer row | return .malformed row.line
      events := event :: events

  let some failure := Ownership.check grants events.reverse | return .pass
  let line := grants.length + 2 + failure.index
  match failure.problem with
  | .missing => return .missing line
  | .stale => return .conflict line "write without authority"
  | .wrongMove => return .conflict line "handoff out of order"
  | .overlap => return .conflict (line - 1) "two writers"

private def repairEvent (row : Row) : Except Verdict Repair.Event :=
  match row.kind, row.args with
  | "member", [id, host] => .ok (.member ⟨id, host⟩)
  | "inventory", rev :: id :: host :: bytes =>
    if bytes.all (· < 256) then .ok (.inventory ⟨rev, ⟨id, host⟩, bytes⟩) else .error (.malformed row.line)
  | "down", [host] => .ok (.down host)
  | "up", [host] => .ok (.up host)
  | "publish", [rev, id, host] => .ok (.publish rev ⟨id, host⟩)
  | "retire", [rev, id, host] => .ok (.retire rev ⟨id, host⟩)
  | "delete", [rev, id, host, readers, repairs] => .ok (.delete rev ⟨id, host⟩ readers repairs)
  | _, _ => .error (.malformed row.line)

/-- One recording covers the replacement of one copy. Each decision
names the directory revision it read before changing the directory. -/
private def copies (header : Row) (rows : List Row) : Verdict := Id.run do
  let log :: segment :: revision :: required :: bytes := header.args | return .malformed 1
  if required == 0 || !bytes.all (· < 256) then return .malformed 1

  match rows.mapM repairEvent with
  | .error verdict => return verdict
  | .ok events =>
    match Repair.replay { log, segment, revision, required, bytes } 2 events with
    | .error (line, reason) => return .conflict line reason
    | .ok state =>
      if state.phase == .done then return .pass
      return .conflict (rows.length + 2) "unfinished replacement"

def check (input : String) : Verdict := Id.run do
  if input.isEmpty then return .missing 1
  match rows input with
  | .error verdict => return verdict
  | .ok [] => return .malformed 1
  | .ok (header :: events) =>
    match header.kind with
    | "open" => return appends header events
    | "copies" => return copies header events
    | "owners" => if header.args.isEmpty then return owners events else return .malformed 1
    | _ => return .malformed 1

end QuorumKit.HistoryChecks.Recording
