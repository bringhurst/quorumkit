import QuorumKit.ABD.History.Replica

/-!
# Can Bo read Steve after Ada loses power?

Run `InterruptedWrite` and `FrozenAnswer` from `tests/cpp/abd/register_test.cpp`
against the Lean peer. Drop the writer after its local save. Then let
Shirley arrive between Bo's query and the last copy of Steve.
-/

open QuorumKit.ABD

namespace SignSteps

private def shop (peer : Nat) (writers : Writers := .single 0) : Replica String :=
  { site := ⟨peer, Group.majority [0, 1, 2], writers⟩, disk := .initial "Moon" }

private def rejected (expected : Failure) (step : Except Failure (Step String)) : Bool :=
  match step with
  | .error reason => reason == expected
  | .ok _ => false

private def deliver (source : Step String) (target : Replica String) : Option (Step String) := do
  let sent ← source.send
  guard (sent.peers.contains target.site.peer)
  (target.receive source.next.site.peer sent.message).toOption

private def steve : Cell String := ⟨⟨1, 0⟩, "Steve"⟩
private def bo : Request := ⟨1, 1⟩

private def interrupted : Option Bool := do
  let sale ← ((shop 0).beginCall (some "Steve")).toOption
  guard (sale.next.disk.generation = 2 ∧ sale.next.disk.reserved = 1)
  guard (sale.completed = none)

  let query ← ((shop 1).beginCall none).toOption
  guard (rejected .busy (query.next.beginCall none))
  let report ← deliver query sale.next
  let copy ← deliver report query.next
  guard (copy.send = some ⟨[0, 2], .copy bo steve⟩ ∧ copy.completed = none)
  guard (copy.next.retry.send = copy.send)

  -- Only B and C remain. The stale query reply cannot count as an ack.
  let late ← deliver report copy.next
  guard (late.next = copy.next ∧ late.send = none)
  let ack ← deliver copy (shop 2)
  let result ← deliver ack copy.next
  guard (result.completed = some (.read bo steve))
  let again ← deliver ack result.next
  guard (again.completed = none ∧ again.next.pending = .idle)

  let restarted ← Replica.reopen copy.next.site copy.next.disk
  let next ← (restarted.beginCall none).toOption
  let lost ← deliver ack next.next
  return next.started == some ⟨1, 2⟩ && lost.next == next.next && lost.completed.isNone

#guard interrupted == some true
#guard rejected .notWriter ((shop 1).beginCall (some "Steve"))

private def frozen : Option Bool := do
  let sale ← ((shop 0).beginCall (some "Steve")).toOption
  let saved ← deliver sale (shop 1)
  let first ← deliver saved sale.next
  let query ← (saved.next.beginCall none).toOption
  let report ← deliver query first.next
  let copy ← deliver report query.next

  let second ← (first.next.beginCall (some "Shirley")).toOption
  let latest ← deliver second copy.next
  guard (latest.next.retry.send = copy.send)
  let ack ← deliver copy second.next
  let result ← deliver ack latest.next
  return result.completed == some (.read bo steve) && result.next.disk.cell.value == "Shirley"

#guard frozen == some true

private def writers : Option Bool := do
  let ada ← ((shop 0 .multi).beginCall (some "Steve")).toOption
  let shirley ← ((shop 1 .multi).beginCall (some "Shirley")).toOption
  guard (ada.next.disk.reserved = 0 ∧ shirley.next.disk.reserved = 0)

  let fromB ← deliver ada shirley.next
  let fromA ← deliver shirley ada.next
  let first ← deliver fromB ada.next
  let second ← deliver fromA shirley.next

  let saved ← deliver first second.next
  guard (saved.next.disk.cell = ⟨⟨1, 1⟩, "Shirley"⟩)
  let a ← deliver saved first.next
  let b ← deliver second a.next
  let done ← deliver b second.next
  guard (done.completed = some (.written bo ⟨1, 1⟩))

  -- B's reservation rules out A's lower tag, even with the same counter.
  let disk := second.next.disk
  guard ((Replica.reopen second.next.site { disk with cell := steve }).isNone)
  let fresh ← Replica.reopen second.next.site disk
  let query ← (fresh.beginCall (some "Ada")).toOption
  let report ← deliver query (shop 2 .multi)
  let copy ← deliver report query.next
  return copy.next.disk.reserved == 2 && copy.next.disk.sequence == 2 &&
    a.completed == some (.written ⟨0, 1⟩ steve.tag)

#guard writers == some true

private def alone : Replica String :=
  { site := ⟨0, Group.majority [0], .multi⟩, disk := .initial "Moon" }

#guard (alone.beginCall (some "")).toOption == some {
  next := { alone with disk := ⟨2, 1, 1, ⟨⟨1, 0⟩, ""⟩⟩ }
  started := some ⟨0, 1⟩
  completed := some (.written ⟨0, 1⟩ ⟨1, 0⟩) }

private def last := { alone with disk.generation := 2^63 - 1 }
#guard rejected .exhausted (last.beginCall none)
#guard rejected .lostReservation ((shop 0).receive 1 (.copy bo steve))
#guard ((shop 1).receive 2 (.copy bo steve)).toOption == some { next := shop 1 }
#guard ((shop 1).receive 2 (.query ⟨2, 0⟩)).toOption == some { next := shop 1 }
#guard ((shop 1).receive 2 (.copy ⟨2, 1⟩ ⟨⟨2, 2⟩, "x"⟩)).toOption == some { next := shop 1 }

end SignSteps
