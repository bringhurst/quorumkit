import QuorumKit.AtomicCommit.History.TwoPhase
import QuorumKit.Sharding.History.Reservation

/-!
# Which office still accepts a correction halfway through a merge?

The north office stops first. Its neighbor can still take requests.
Crash the coordinator after every save. Lose the reply and retry the
same command before asking the next coordinator what remains to do.
-/

namespace HistoryTests.PartitionStops
open QuorumKit.Sharding QuorumKit.Sharding.Handoff QuorumKit.AtomicCommit

/-- Authenticate a decision by reading that transaction's committed
journal. Compose the two protocol proofs here so each library can still
build from its own rules. The coordinator needs every prepare and a
separate partition stop for every source, even two in one group. -/
theorem authorized {size : Nat} {table : RangeMap size} {s t : Handoff size}
    {operation : Nat} {result : Decision} {journal : QuorumKit.AtomicCommit.History.Journal}
    (run : Run (initial table) s) (publish : s.step (.update operation (.publish result)) = some t)
    (votes : QuorumKit.AtomicCommit.History.Run ⟨result.operation, result.groups⟩ {} journal)
    (authentic : result ∈ s.decisions → journal.decision = some (if result.commit then .commit else .abort)) :
    (∀ group ∈ result.groups, (journal.part group).vote = some .prepared) ∧
    ∃ task, s.directory.lookup operation = some task ∧ ∀ row ∈ task.edit.sources,
      ∃ before after : Handoff size, before.step (.stop operation row) = some after ∧ Run after s := by
  obtain ⟨task, _, lookup, _, same, recorded, stops⟩ := publication publish
  have chosen := authentic recorded
  rw [same] at chosen
  have safe := (votes.preserve (QuorumKit.AtomicCommit.History.start _)).1

  refine ⟨safe.ready chosen, task, lookup, fun row source => ?_⟩
  obtain ⟨before, after, _, saved, _, _, _, _, tail⟩ := run.fence_origin (stops row source)
  exact ⟨before, after, saved, tail⟩

private def parent : Row 16 := ⟨⟨12, 4⟩, 7, 1⟩
private def neighbor : Row 16 := ⟨⟨4, 12⟩, 8, 1⟩
private def north : Row 16 := ⟨⟨12, 0⟩, 7, 2⟩
private def south : Row 16 := ⟨⟨0, 4⟩, 9, 2⟩
private def merged : Row 16 := ⟨parent.arc, 7, 3⟩
private def archive : Row 16 := ⟨parent.arc, 10, 4⟩

private def divide : Edit 16 := ⟨41, 0, [parent], [north, south]⟩
private def join : Edit 16 := ⟨42, 1, [north, south], [merged]⟩
private def move : Edit 16 := ⟨43, 2, [merged], [archive]⟩
private def begin := (RangeMap.check [parent, neighbor]).map initial

private def owners (s : Handoff 16) (key : Fin 16) : List Nat :=
  (s.gates (fun group => if group = 7 then 90 else 1)).filterMap fun gate =>
    let request : Request 16 := ⟨⟨1, 1, 1⟩, key, gate.route⟩
    if (gate.apply request).2 == .accepted then some gate.row.group else none

-- Send every participant to its own prepare slot. One repeated vote
-- cannot fill a missing slot in this operation's transaction.
private def commit (edit : Edit 16) (groups : List Nat) : Option (Event 16) := do
  let tx : Transaction := ⟨edit.operation, groups⟩
  let votes := groups.filterMap fun group =>
    let disk := Participant.prepare {} tx tx group .prepared
    disk.vote.map (fun vote => Reply.mk tx group vote)
  let .commit ← tx.decide none votes | none
  return .decide edit ⟨edit.operation, groups, true⟩

private def request (s : Handoff 16) (op : Nat) : Option (Event 16) := do
  match ← s.resume op with
  | .decide edit groups => commit edit groups
  | .seal => return .update op (.seal [41, 42])
  | .verify =>
    guard (s.step (.update op (.verify [41]))).isNone
    return .update op (.verify [41, 42])
  | .send event => return event
  | .done => none

private def retry (s : Handoff 16) (event : Event 16) : Option (Handoff 16) := do
  let saved ← s.step event
  let recovered ← saved.step .restart
  guard (recovered.step event).isNone

  -- An untouched key remains writable through all three moves.
  guard (owners recovered 5 == [8])
  guard ((List.finRange 16).all fun key => (owners recovered key).length ≤ 1)
  return recovered

private def advance (s : Handoff 16) (op count : Nat) : Option (Handoff 16) :=
  (List.range count).foldlM (fun state _ => do retry state (← request state op)) s

private def afterSplit : Option (Handoff 16) := do
  let original ← begin
  let pending ← retry original (.reserve divide)
  guard (pending.step (.stop 41 parent)).isNone
  guard (pending.step (.decide { divide with version := 5 } ⟨41, [7, 8, 9], true⟩)).isNone
  guard (pending.step (.decide divide ⟨41, [7, 8], true⟩)).isNone

  let committed ← advance pending 41 1
  guard (committed.step (.update 41 .abort)).isNone
  guard (committed.step (.start 41 north)).isNone
  let changed ← advance committed 41 5
  guard (changed.directory.version == 1 && (owners changed 14).isEmpty)
  guard (changed.step (.start 41 north)).isNone

  let opened ← advance changed 41 2
  guard (owners opened 14 == [7] && (owners opened 1).isEmpty)
  let ready ← advance opened 41 1
  guard (ready.resume 41 == some .done && owners ready 1 == [9])
  return ready

private def partialMerge : Option (Handoff 16) := do
  let pending ← retry (← afterSplit) (.reserve join)
  let stopped ← advance pending 42 2
  guard ((owners stopped 14).isEmpty && owners stopped 1 == [9])
  guard (stopped.resume 42 == some (.send (.stop 42 south)))
  guard (stopped.step (.stop 41 south)).isNone
  guard (stopped.step (.update 42 .freeze)).isNone
  guard (stopped.step (.update 42 .abort)).isNone
  guard (stopped.step (.update 42 (.publish ⟨42, [7, 8, 9], true⟩))).isNone
  return stopped

-- Two source rows can belong to the same group. Its vote counts once.
-- A stop on the northern row leaves the southern row open.
private def oneGroup : Option Bool := do
  let other := { south with group := north.group }
  let table ← RangeMap.check [north, other, neighbor]
  let edit := { join with version := 0, sources := [north, other] }
  let pending ← retry (initial table) (.reserve edit)
  let task ← pending.directory.lookup 42
  guard (task.groups = [7, 8])
  let stopped ← advance pending 42 2
  guard (stopped.step (.update 42 .freeze)).isNone
  guard ((owners stopped 14).isEmpty && owners stopped 1 == [7])
  let both ← advance stopped 42 1
  return (owners both 1).isEmpty && both.resume 42 == some (.send (.update 42 .freeze))

#guard oneGroup == some true

private def transferred : Option (Handoff 16) := do
  let ready ← advance (← partialMerge) 42 7
  guard (ready.resume 42 == some .done && owners ready 1 == [7])
  let pending ← retry ready (.reserve move)
  let done ← advance pending 43 8
  guard (done.resume 43 == some .done)
  guard (done.step (.start 41 south)).isNone
  guard (done.step (.reserve { move with operation := 41, version := 3 })).isNone

  -- All four stopped assignments remain on disk. Even a new leader
  -- of group 7 cannot accept a call under any of their old routes.
  guard (done.fences.length == 4 && done.installed.length == 6)
  guard ((done.gates (fun _ => 91)).all fun gate =>
    let old : Request 16 := ⟨⟨1, 1, 2⟩, 14, parent.route 91⟩
    (gate.apply old).2 == .retry)
  return done

#guard (transferred.map fun s => (s.directory.version, owners s 14, owners s 1)) == some (3, [10], [10])

private def aborted : Option (List Nat) := do
  let pending ← retry (← begin) (.reserve divide)
  let task ← pending.directory.lookup 41
  let rejected ← retry pending (.decide divide (decision task false))
  guard (rejected.step (.decide divide (decision task true))).isNone
  guard (rejected.step (.stop 41 parent)).isNone
  let done ← advance rejected 41 1
  guard (done.resume 41 == some .done)
  return owners done 14

#guard aborted == some [7]

-- Publish two changes from version zero. Delay the first group's start
-- until the other move changes the revision. Only its own row matters.
private def remote : Option (List Nat × List Nat) := do
  let first : Row 16 := ⟨⟨0, 2⟩, 1, 1⟩
  let fourth : Row 16 := ⟨⟨6, 8⟩, 4, 1⟩
  let last : Row 16 := ⟨⟨10, 0⟩, 6, 1⟩
  let table ← RangeMap.check [first, ⟨⟨2, 4⟩, 2, 1⟩, ⟨⟨4, 6⟩, 8, 1⟩, fourth, ⟨⟨8, 10⟩, 5, 1⟩, last]

  let reserved ← retry (initial table) (.reserve ⟨51, 0, [first], [⟨first.arc, 11, 2⟩]⟩)
  guard (reserved.step (.reserve ⟨52, 0, [last], [⟨last.arc, 12, 2⟩]⟩)).isNone
  let both ← retry reserved (.reserve ⟨53, 0, [fourth], [⟨fourth.arc, 13, 2⟩]⟩)

  let waiting ← advance both 51 7
  let newer ← advance waiting 53 8
  guard (newer.directory.version == 2 && (owners newer 0).isEmpty)
  let ready ← advance newer 51 1
  return (owners ready 0, owners ready 6)

#guard remote == some ([11], [13])

end HistoryTests.PartitionStops
