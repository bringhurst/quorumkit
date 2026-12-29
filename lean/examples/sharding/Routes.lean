import QuorumKit.Sharding.Routing

/-!
# Can the leader at term 90 still accept Bob's request?

Delay a command for each half and a reply about key 14. After the split
one half keeps the old leader. Expect both commands to fail.
-/

open QuorumKit.Sharding

private def result : Result → String
  | .accepted => "accepted"
  | .duplicate => "duplicate"
  | .retry => "retry"

def main : IO Unit := do
  let parent : Gate 16 := { row := ⟨⟨12, 4⟩, 7, 5⟩, term := 90 }
  let high : Request 16 := ⟨⟨4, 2, 1⟩, 14, parent.route⟩
  let low : Request 16 := ⟨⟨4, 2, 2⟩, 0, parent.route⟩
  -- The old writer has to stop even if it never hears about the new map.
  let old := parent.stop parent.row parent.term

  let left : Row 16 := ⟨⟨12, 0⟩, 9, 6⟩
  let right : Row 16 := ⟨⟨0, 4⟩, 7, 6⟩
  let some table := RangeMap.check [left, right, ⟨⟨4, 12⟩, 8, 3⟩]
    | throw (IO.userError "incomplete split")
  let some west := old.child table left 1 | throw (IO.userError "west closed")
  let some east := old.child table right 90 | throw (IO.userError "east closed")

  -- Term 90 arrives last. It belongs to the previous assignment.
  let some route := refresh (some west.route) parent.route | throw (IO.userError "read map")
  let fresh := { high with route }
  let (saved, status) := west.apply fresh

  IO.println s!"key 14: group {route.group}, generation {route.generation}, term {route.term}"
  IO.println s!"old group: {result (old.apply high).2}, same leader: {result (east.apply low).2}"
  IO.println s!"old reply confirms absence: {confirmsAbsence table (fun _ => 1) high high}"
  IO.println s!"mixed inventory: {result (west.apply fresh [high, low]).2}"
  IO.println s!"new route: {result status}, second delivery: {result (saved.apply fresh).2}"
