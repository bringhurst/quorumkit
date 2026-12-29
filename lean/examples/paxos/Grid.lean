import QuorumKit.Paxos.Families

/-!
# Can two desks give Alice the berth after a power cut?

Unplug A and D. Can B still finish a ballot? Can anyone start one?
Each voter shares a power cord with the desk on the other floor.
See Howard, Malkhi and Spiegelman, *Flexible Paxos*, Figure 3b.
-/

open QuorumKit.Paxos

-- A is bit zero. ABC is 1 + 2 + 4. AD is 1 + 8.
private def grid : Families := ⟨6, [7, 56], [9, 18, 36]⟩

private def report (closed : String) (openDoors : List Peer) : IO Unit := do
  let prepare := grid.covers grid.prepares openDoors
  let accept := grid.covers grid.accepts openDoors
  IO.println s!"Closed {closed}: prepare={prepare} accept={accept}"

def main : IO Unit := do
  unless grid.valid do throw (IO.userError "Check the voting sets")
  report "AD" [1, 2, 4, 5]
  report "AB" [2, 3, 4, 5]
  report "ABC" [3, 4, 5]

  let alice : Vote String := ⟨1, "Alice"⟩
  unless grid.learned alice [(1, alice), (4, alice)] do throw (IO.userError "Missing column BE")

  -- The lower floor prepares the next ballot. Only E remembers the winning pair.
  let replies := [⟨3, 2, none⟩, ⟨4, 2, some alice⟩, ⟨5, 2, none⟩]
  IO.println (repr (grid.propose 2 replies "Bob"))
