import QuorumKit.HistoryChecks.AppendResults
import QuorumKit.HistoryChecks.Ownership
import QuorumKit.HistoryChecks.ReplicatedLog

/-!
# What could a caller check without seeing the disks?

Read one recording in source sequence. Keep replies, committed lists and
operator evidence separate. No model, voter or clock enters this replay.
A lost reply has a call on the tape. A gap in the tape means that the
operator cannot vouch for every step of the handoff.
-/

open QuorumKit.HistoryChecks
open AppendResults Ownership

namespace Replay

abbrev Fee := RecordedAppend (Nat × Nat) (Nat × String)

inductive Fact where
  | call (request key : Nat) (name : String)
  | reply (charge : Fee)
  | read (reader log : Nat) (records : List Fee)
  | segment (stream : Stream) (copies : List Nat)
  | ack (message : Ack)
  | issue (charge : Fee)
  | fence (stream : Stream) (copy length : Nat)
  | closed (log length : Nat) (responders : List Nat)
  | grant (key : Nat) (writer : Writer)
  | accept (key : Nat) (writer : Writer)
  | retire (operation key : Nat) (writer : Writer)
  | publish (operation : Nat)
  | activate (operation key : Nat) (writer : Writer) (path : List (Nat × Nat))
  | gap (scope : String)
  | other
  | done

structure Note where
  tick : Nat
  fact : Fact

private def decodeFee (fields : List String) : Option Fee := do
  let [request, key, name, log, offset] := fields | none
  return ⟨← request.toNat?, (← log.toNat?, ← offset.toNat?), (← key.toNat?, name)⟩

private def writer (group generation term : String) : Option Writer := do
  return ⟨← group.toNat?, ← generation.toNat?, ← term.toNat?⟩

private def tip (text : String) : Option (Nat × Nat) := do
  let [log, length] := text.splitOn ":" | none
  return (← log.toNat?, ← length.toNat?)

private def decode (fields : List String) (operator : Bool) : Option Fact := do
  match fields with
  | ["call", request, key, name] => return .call (← request.toNat?) (← key.toNat?) name
  | "reply" :: charge => return .reply (← decodeFee charge)
  | "read" :: reader :: log :: records =>
    let entries := (String.intercalate " " records).splitOn ","
    let charges ← entries.mapM fun entry => decodeFee (entry.splitOn " ")
    return .read (← reader.toNat?) (← log.toNat?) charges
  | ["end"] => return .done
  | _ => guard operator

  match fields with
  | ["segment", log, generation, "0", "0", source, copies] =>
    -- Each district log has one segment. The first record starts at zero.
    let active ← (copies.splitOn ",").mapM String.toNat?
    guard (active.contains (← source.toNat?))
    return .segment ⟨← log.toNat?, ← generation.toNat?⟩ active
  | ["ack", log, generation, copy, length] =>
    return .ack ⟨⟨← log.toNat?, ← generation.toNat?⟩, ← copy.toNat?, ← length.toNat?⟩
  | "issue" :: charge => return .issue (← decodeFee charge)
  | ["fence", log, generation, copy, length] =>
    return .fence ⟨← log.toNat?, ← generation.toNat?⟩ (← copy.toNat?) (← length.toNat?)
  | ["seal", log, length, copies] =>
    return .closed (← log.toNat?) (← length.toNat?) (← (copies.splitOn ",").mapM String.toNat?)
  | ["grant", key, group, generation, term] =>
    return .grant (← key.toNat?) (← writer group generation term)
  | ["accept", request, key, group, generation, term] =>
    guard request.toNat?.isSome
    return .accept (← key.toNat?) (← writer group generation term)
  | ["retire", operation, key, group, generation, term] =>
    return .retire (← operation.toNat?) (← key.toNat?) (← writer group generation term)
  | ["map", operation, _] => return .publish (← operation.toNat?)
  | ["activate", operation, key, group, generation, term, path] =>
    return .activate (← operation.toNat?) (← key.toNat?) (← writer group generation term)
      (← (path.splitOn ",").mapM tip)
  | ["gap", scope] =>
    guard (["ack", "grant", "fence", "source"].contains scope)
    return .gap scope
  | "save" :: copy :: charge =>
    guard (copy.toNat?.isSome && (decodeFee charge).isSome)
    return .other
  | "raft" :: _ :: term :: size :: verb :: group :: record =>
    guard (term.toNat?.isSome && size.toNat?.isSome && group.toNat?.isSome)
    guard (["read", "snapshot", "cut", "heal", "crash", "put"].contains verb)
    guard ((verb == "put") == !record.isEmpty)
    return .other
  | ["lost", _] | ["pause", _] | ["resume", _] | ["return", _]
  | ["suffix", _, _, _] | ["reserve", _, _, _] | ["trim", _, _, _, _] | ["erase", _, _, _]
  | ["stale", "coordinator", "route", "batch", "refused"]
  | "copy" :: _ :: _ :: _ :: _ :: _ :: _ | "inventory" :: _ :: _ :: _ :: _ :: _ => return .other
  | _ => none

private def lists (notes : List Note) : String := Id.run do
  let mut seen := []
  let mut compared := false
  for note in notes do
    let .read reader log records := note.fact | continue
    let current := ReplicatedLog.Reading.mk reader records
    for (tick, prior, reading) in seen do
      if prior != log then continue
      compared := true
      if let some problem := ReplicatedLog.check [reading, current] then
        return s!"fail ticks {tick},{note.tick} log {log} offset {problem.offset}"
    seen := (note.tick, log, current) :: seen
  return if compared then "pass" else "missing second reader"

/-- Report the most recent conflicting observation with the new one. -/
private def priorConflict (seen : List (Nat × Fee)) (charge : Fee) : Option Nat :=
  seen.findSome? fun (tick, prior) =>
    if (conflict [prior, charge]).isSome then some tick else none

private def results (notes : List Note) : String := Id.run do
  let mut charges : List (Nat × Fee) := []
  let mut reads := []
  let mut calls : List (Nat × Nat × String) := []
  let mut observed : List (Nat × Fee) := []
  for note in notes do
    match note.fact with
    | .call number key name =>
      if calls.any (fun prior => prior.1 == number && prior.2 != (key, name)) then
        return s!"fail tick {note.tick} request {number} reused"
      calls := (number, key, name) :: calls
    | .read _ log records =>
      -- Every list starts at zero. An extra record beyond the last
      -- reply can also contradict a charge on another log.
      for (charge, offset) in records.zipIdx do
        if charge.position != (log, offset) then
          return s!"fail tick {note.tick} log {log} offset {offset}"
        if let some tick := priorConflict observed charge then
          return s!"fail ticks {tick},{note.tick} request {charge.request}"
        observed := (note.tick, charge) :: observed
      reads := (note.tick, log, records) :: reads
    | .reply charge | .issue charge =>
      unless calls.contains (charge.request, charge.value) do return s!"missing call at {note.tick}"
      if let some tick := priorConflict observed charge then
        return s!"fail ticks {tick},{note.tick} request {charge.request}"
      observed := (note.tick, charge) :: observed
      charges := (note.tick, charge) :: charges
    | _ => pure ()

  if charges.isEmpty then return "missing append result"
  for (tick, charge) in charges.reverse do
    let (log, offset) := charge.position
    let mut covered := false
    for (readTick, origin, records) in reads.reverse do
      if origin != log then continue
      match checkRead offset charge records with
      | some false => return s!"fail ticks {tick},{readTick} log {log} offset {offset}"
      | some true => covered := true
      | none => pure ()
    unless covered do return s!"missing covering read for {tick}"
  return "pass"

private def issues (notes : List Note) (operator : Bool) : String := Id.run do
  let mut received := []
  let mut streams : List (Stream × List Nat) := []
  let mut issued : List (Nat × Fee) := []
  let mut sealed : List Nat := []
  let mut gap := false
  for note in notes do
    match note.fact with
    | .segment stream copies => streams := (stream, copies) :: streams
    | .ack message => received := message :: received
    | .gap "ack" | .gap "source" => gap := true
    | .reply charge =>
      if operator && !issued.any (fun entry => entry.2.request == charge.request) then
        return s!"missing issue at {note.tick}"
    | .issue charge =>
      let (log, offset) := charge.position
      if sealed.contains log then return s!"fail tick {note.tick} issue after seal"
      let some (stream, copies) := streams.find? (fun pair => pair.1.segment == log)
        | return s!"missing segment at {note.tick}"
      match checkIssue ⟨stream, copies, offset, received, gap⟩ with
      | .pass => issued := (note.tick, charge) :: issued
      | .missing => return s!"missing ACK at {note.tick}"
      | .malformed => return s!"malformed active set at {note.tick}"
      | .behind copy length => return s!"fail tick {note.tick} disk {copy} length {length}"
    | .closed log length _ =>
      sealed := log :: sealed
      for (tick, charge) in issued do
        if charge.position.1 == log && !checkSeal charge.position.2 length then
          return s!"fail ticks {tick},{note.tick} short seal"
    | _ => pure ()
  return if issued.isEmpty then "missing issues" else "pass"

private def successor (notes : List Note) (operation key : Nat) : Option Writer :=
  notes.findSome? fun note => match note.fact with
    | .activate change token next _ =>
      if change == operation && token == key then some next else none
    | _ => none

/-- Link each retirement to the committed operation on that key. The
single map entry commits every row of the transaction together. -/
private def ownership (notes : List Note) : String := Id.run do
  let mut streams : List (Stream × List Nat) := []
  let mut reports : List (Stream × Nat × Nat) := []
  let mut grants := []
  let mut moves : List Transfer := []
  let mut steps : List (Nat × Event) := []
  for note in notes do
    match note.fact with
    | .grant key owner =>
      if !steps.isEmpty then return s!"malformed initial grant at {note.tick}"
      grants := (key, owner) :: grants
    | .segment stream copies => streams := (stream, copies) :: streams
    | .fence stream copy length => reports := (stream, copy, length) :: reports
    | .closed log length responders =>
      let some (stream, active) := streams.find? (fun pair => pair.1.segment == log)
        | return s!"missing segment at {note.tick}"
      if responders.isEmpty || !decide responders.Nodup then return s!"malformed seal at {note.tick}"
      let mut counts := []
      for copy in responders do
        unless active.contains copy do return s!"fail tick {note.tick} unknown disk {copy}"
        let some (_, _, count) := reports.find? (fun row => row.1 == stream && row.2.1 == copy)
          | return s!"missing fence for disk {copy} at {note.tick}"
        counts := count :: counts
      unless counts.min? == some length do return s!"fail tick {note.tick} seal length"
    | .accept key owner => steps := (note.tick, .accept key owner) :: steps
    | .retire operation key prior =>
      let some next := successor notes operation key | return s!"missing activation for {note.tick}"
      let move : Transfer := ⟨operation, key, prior, next⟩
      moves := move :: moves
      steps := (note.tick, .retire move) :: steps
    | .publish operation =>
      for move in moves do
        if move.operation == operation then steps := (note.tick, .commit move) :: steps
    | .activate operation key owner _ =>
      let some move := moves.find? (fun item => item.operation == operation && item.key == key)
        | return s!"missing retirement at {note.tick}"
      steps := (note.tick, .activate { move with successor := owner }) :: steps
    | .gap "fence" | .gap "grant" | .gap "source" => return s!"missing link at {note.tick}"
    | _ => pure ()

  let ordered := steps.reverse
  if grants.isEmpty || moves.isEmpty then return "missing grants"
  match Ownership.check grants (ordered.map Prod.snd) with
  | none => return "pass"
  | some failure =>
    let tick := (ordered[failure.index]?.map Prod.fst).getD 0
    let reason := match failure.problem with
      | .stale => "stale writer"
      | .overlap => "two active writers"
      | .wrongMove => "wrong operation"
      | .missing => "missing evidence"
    return s!"fail tick {tick} {reason}"

private def lineage (notes : List Note) : String := Id.run do
  let mut ends : List (Nat × Nat) := []
  let mut owners : List (Nat × Nat) := []
  let mut paths : List (Nat × List (Nat × Nat)) := []
  let mut charges : List Fee := []
  for note in notes do
    match note.fact with
    | .grant key owner => owners := (key, owner.group) :: owners
    | .issue charge => charges := charge :: charges
    | .gap "source" | .gap "grant" => return s!"missing path at {note.tick}"
    | .closed log length _ => ends := (log, length) :: ends
    | .activate _ key next installed =>
      let some source := owners.lookup key | return s!"missing parent at {note.tick}"
      let some length := ends.lookup source | return s!"missing seal at {note.tick}"
      let expected := (paths.lookup key).getD [] ++ [(source, length)]
      if checkPath (some expected) (some installed) != some true then
        return s!"fail tick {note.tick} key {key}"
      for charge in charges do
        if charge.value.1 == key && !checkPosition installed charge.position.1 charge.position.2 then
          return s!"fail tick {note.tick} request {charge.request}"
      owners := (key, next.group) :: owners
      paths := (key, installed) :: paths
    | _ => pure ()
  return if paths.isEmpty then "missing paths" else "pass"

private def replay (file : String) : IO Unit := do
  let header :: lines := (← IO.FS.readFile file).trimAsciiEnd.toString.splitOn "\n"
    | throw (IO.userError "empty recording")
  let ["registry2", host, view] := header.splitOn " " | throw (IO.userError "unknown format")
  unless ["model", "native", "java"].contains host && ["caller", "operator"].contains view do
    throw (IO.userError "unknown source")

  let operator := view == "operator"
  let mut notes : List Note := []
  let mut last := 0
  let mut ended := false
  for line in lines do
    let time :: fields := line.splitOn " " | throw (IO.userError "bad line")
    let some tick := time.toNat? | throw (IO.userError line)
    let some fact := decode fields operator | throw (IO.userError line)
    if tick ≤ last || ended then throw (IO.userError "events out of sequence")
    if operator && tick > last + 1 then notes := ⟨last + 1, .gap "source"⟩ :: notes
    ended := match fact with | .done => true | _ => false
    notes := ⟨tick, fact⟩ :: notes
    last := tick

  unless ended do throw (IO.userError "missing end")
  let history := notes.reverse
  IO.println header
  IO.println s!"lists {lists history}"
  IO.println s!"results {results history}"
  IO.println s!"issue {issues history operator}"
  IO.println s!"ownership {ownership history}"
  IO.println s!"lineage {lineage history}"

end Replay

def main (files : List String) : IO Unit := do
  if files.isEmpty then throw (IO.userError "expected Registry recording")
  for file in files do Replay.replay file
