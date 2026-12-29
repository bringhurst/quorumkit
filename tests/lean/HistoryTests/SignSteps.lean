import QuorumKit.ABD.History.Replica

/-!
# Can Bob read Steve after Alice loses power?

Run `InterruptedWrite` and `FrozenAnswer` from `tests/cpp/abd/register_test.cpp`
against the Lean peer. Drop the writer after its local save. Then let
Shirley arrive between Bob's query and the last copy of Steve.
-/

open QuorumKit.ABD

namespace SignSteps

private def replica (peer : Nat) (writers : Writers := .single 0) : Replica String :=
  { site := ⟨peer, Group.majority [0, 1, 2], writers⟩, disk := .initial "Gale" }

private def rejected (expected : Failure) (step : Except Failure (Step String)) : Bool :=
  match step with
  | .error reason => reason == expected
  | .ok _ => false

private def deliver (source : Step String) (target : Replica String) : Option (Step String) := do
  let sent ← source.send
  guard (sent.peers.contains target.site.peer)
  (target.receive source.next.site.peer sent.message).toOption

private def steve : Cell String := ⟨⟨1, 0⟩, "Steve"⟩
private def bob : Request := ⟨1, 1⟩

private def interrupted : Option Bool := do
  let update ← ((replica 0).beginCall (some "Steve")).toOption
  guard (update.next.disk.generation = 2 ∧ update.next.disk.reserved = 1)
  guard (update.completed = none)

  let query ← ((replica 1).beginCall none).toOption
  guard (rejected .busy (query.next.beginCall none))
  let report ← deliver query update.next
  let copy ← deliver report query.next
  guard (copy.send = some ⟨[0, 2], .copy bob steve⟩ ∧ copy.completed = none)
  guard (copy.next.retry.send = copy.send)

  -- Only B and C remain. The stale query reply cannot count as an ack.
  let late ← deliver report copy.next
  guard (late.next = copy.next ∧ late.send = none)
  let ack ← deliver copy (replica 2)
  let result ← deliver ack copy.next
  guard (result.completed = some (.read bob steve))
  let again ← deliver ack result.next
  guard (again.completed = none ∧ again.next.pending = .idle)

  let restarted ← Replica.reopen copy.next.site copy.next.disk
  let next ← (restarted.beginCall none).toOption
  let lost ← deliver ack next.next
  return next.started == some ⟨1, 2⟩ && lost.next == next.next && lost.completed.isNone

#guard interrupted == some true
#guard rejected .notWriter ((replica 1).beginCall (some "Steve"))

private def frozen : Option Bool := do
  let update ← ((replica 0).beginCall (some "Steve")).toOption
  let saved ← deliver update (replica 1)
  let first ← deliver saved update.next
  let query ← (saved.next.beginCall none).toOption
  let report ← deliver query first.next
  let copy ← deliver report query.next

  let second ← (first.next.beginCall (some "Shirley")).toOption
  let latest ← deliver second copy.next
  guard (latest.next.retry.send = copy.send)
  let ack ← deliver copy second.next
  let result ← deliver ack latest.next
  return result.completed == some (.read bob steve) && result.next.disk.cell.value == "Shirley"

#guard frozen == some true

private def writers : Option Bool := do
  let alice ← ((replica 0 .multi).beginCall (some "Steve")).toOption
  let shirley ← ((replica 1 .multi).beginCall (some "Shirley")).toOption
  guard (alice.next.disk.reserved = 0 ∧ shirley.next.disk.reserved = 0)

  let fromB ← deliver alice shirley.next
  let fromA ← deliver shirley alice.next
  let first ← deliver fromB alice.next
  let second ← deliver fromA shirley.next

  let saved ← deliver first second.next
  guard (saved.next.disk.cell = ⟨⟨1, 1⟩, "Shirley"⟩)
  let a ← deliver saved first.next
  let b ← deliver second a.next
  let done ← deliver b second.next
  guard (done.completed = some (.written bob ⟨1, 1⟩))

  -- B's reservation rules out A's lower tag, even with the same counter.
  let disk := second.next.disk
  guard ((Replica.reopen second.next.site { disk with cell := steve }).isNone)
  let fresh ← Replica.reopen second.next.site disk
  let query ← (fresh.beginCall (some "Alice")).toOption
  let report ← deliver query (replica 2 .multi)
  let copy ← deliver report query.next
  return copy.next.disk.reserved == 2 && copy.next.disk.sequence == 2 &&
    a.completed == some (.written ⟨0, 1⟩ steve.tag)

#guard writers == some true

private def alone : Replica String :=
  { site := ⟨0, Group.majority [0], .multi⟩, disk := .initial "Gale" }

#guard (alone.beginCall (some "")).toOption == some {
  next := { alone with disk := ⟨2, 1, 1, ⟨⟨1, 0⟩, ""⟩⟩ }
  started := some ⟨0, 1⟩
  completed := some (.written ⟨0, 1⟩ ⟨1, 0⟩) }

private def last := { alone with disk.generation := 2^63 - 1 }
#guard rejected .exhausted (last.beginCall none)
#guard rejected .lostReservation ((replica 0).receive 1 (.copy bob steve))
#guard ((replica 1).receive 2 (.copy bob steve)).toOption == some { next := replica 1 }
#guard ((replica 1).receive 2 (.query ⟨2, 0⟩)).toOption == some { next := replica 1 }
#guard ((replica 1).receive 2 (.copy ⟨2, 1⟩ ⟨⟨2, 2⟩, "x"⟩)).toOption == some { next := replica 1 }

end SignSteps
