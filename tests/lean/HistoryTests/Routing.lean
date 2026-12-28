import QuorumKit.Sharding.History.Routing

/-!
# Which half still has the same leader?

Group 7 keeps key 0 at term 90. Key 14 moves to group 9 at term 1.
An old command for key 0 still matches the group, term and interval.
Drop the generation check and it goes through.
-/

namespace HistoryTests.Routing
open QuorumKit.Sharding

private def old : Gate 16 := ⟨⟨⟨12, 4⟩, 7, 5⟩, 90, false, []⟩
private def west : Gate 16 := ⟨⟨⟨12, 0⟩, 9, 6⟩, 1, false, []⟩
private def east : Gate 16 := ⟨⟨⟨0, 4⟩, 7, 6⟩, 90, false, []⟩
private def rest : Row 16 := ⟨⟨4, 12⟩, 8, 3⟩

private def current : RangeMap 16 := ⟨⟨[west.row, east.row, rest], by decide⟩, by decide⟩
private def terms (group : Nat) := if group = 7 then 90 else 1
private def call : Request 16 := ⟨⟨4, 2, 1⟩, 14, old.route⟩
private def late : Request 16 := ⟨⟨4, 2, 2⟩, 0, old.route⟩
private def moved := { call with route := west.route }
private def stopped := old.stop old.row old.term

example : refresh (some west.route) old.route = some west.route := by decide
example : refresh (some east.route) west.route = none := by decide
example : refresh (some east.route) ⟨7, 6, 89⟩ = some east.route := by decide
example : current.request 14 terms call.id = some moved := by decide
example : (Cache.mk [rest] (by decide)).request 14 terms call.id = none := by decide

-- Advertising group 9 has no effect on an isolated group 7.
example : (old.apply call).2 = .accepted := by decide
example : old.child current west.row 1 = none := by decide
example : old.stop west.row west.term = old := by decide
example : old.stop old.row 89 = old := by decide
example : stopped.child current west.row 1 = some west := by decide
example : stopped.child current east.row 90 = some east := by decide
example : stopped.child current rest 1 = none := by decide
example : stopped.apply call = (stopped, .retry) := by decide

-- A route alone cannot identify which range to retire.
private def other : Gate 16 := { old with row.arc := ⟨4, 12⟩ }

private def stopByRoute (gate : Gate 16) (expected : Route) : Gate 16 :=
  if expected = gate.route then { gate with retired := true } else gate

example : (stopByRoute other old.route).retired := by decide
example : other.stop old.row old.term = other := by decide
example : (other.stop old.row old.term).allows { call with key := 8 } := by decide

example : confirmsAbsence current terms moved moved = true := by decide
example : confirmsAbsence current terms call call = false := by decide
example : confirmsAbsence current terms moved call = false := by decide
example : confirmsAbsence current terms moved { moved with id.boot := 1 } = false := by decide

example : west.apply moved [late] = (west, .retry) := by decide
example : west.apply moved [{ late with route := west.route }] = (west, .retry) := by decide
example : (west.apply moved [moved]).2 = .accepted := by decide

private def saved := (west.apply moved).1

example : saved.apply moved = (saved, .duplicate) := by decide
example : (saved.apply { moved with id.boot := 3 }).2 = .accepted := by decide
example : (saved.apply { moved with id.sender := 5 }).2 = .accepted := by decide

private def skipGeneration (gate : Gate 16) (request : Request 16) : Bool :=
  gate.allows { request with route.generation := gate.row.generation }

example : east.apply late = (east, .retry) := by decide
example : skipGeneration east late = true := by decide

end HistoryTests.Routing
