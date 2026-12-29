import QuorumKit.Paxos.Families

/-!
# Do two replies settle the drawing?

A and B share a floor. B and E share a column. Only the column can
choose Alice. Check each of the 64 ways to leave desks online.
-/

namespace GridTests

open QuorumKit.Paxos

private def grid : Families := ⟨6, [7, 56], [9, 18, 36]⟩
private def alice : Vote String := ⟨1, "Alice"⟩

example : grid.valid = true := by decide
example : grid.learned alice [(0, alice), (1, alice)] = false := by decide
example : grid.learned alice [(1, alice), (1, alice)] = false := by decide
example : grid.learned alice [(1, alice), (4, ⟨2, "Alice"⟩)] = false := by decide
example : grid.learned alice [(1, alice), (4, ⟨1, "Bob"⟩)] = false := by decide
example : grid.learned alice [(1, alice), (4, alice)] = true := by decide

private def promises : List (Promise String) := [⟨3, 2, none⟩, ⟨4, 2, some alice⟩, ⟨5, 2, none⟩]
example : grid.propose 2 promises "Bob" = some ⟨2, "Alice"⟩ := by decide
example : grid.propose 2 promises.tail "Bob" = none := by decide
example : grid.propose 3 promises "Bob" = none := by decide
example : grid.propose 2 (⟨6, 2, none⟩ :: promises) "Bob" = none := by decide

-- DEF have all answered. A repeated E or a vote from this ballot
-- would give the proposer a bad row even with a whole floor present.
example : grid.propose 2 (⟨4, 2, none⟩ :: promises) "Bob" = none := by decide
example : grid.propose 2 (⟨0, 2, some ⟨2, "Bob"⟩⟩ :: promises) "Bob" = none := by decide

-- AB would miss DEF. ADE would give E a role already covered by AD.
example : ({ grid with accepts := [3, 9, 18, 36] }).valid = false := by decide
example : ({ grid with accepts := [9, 18, 25, 36] }).valid = false := by decide
example : ({ grid with accepts := [18, 36, 73] }).valid = false := by decide
example : ({ grid with prepares := [7, 7, 56] }).valid = false := by decide
example : ({ grid with prepares := [56, 7] }).valid = false := by decide
example : ({ grid with prepares := [] }).valid = false := by decide
example : ({ grid with accepts := [0] }).valid = false := by decide
example : ({ grid with size := 0 }).valid = false := by decide
example : ({ grid with size := 65 }).valid = false := by decide

private def last : Families := ⟨64, [2 ^ 63], [2 ^ 63]⟩
#guard last.valid && last.members (2 ^ 63) == [63]

-- Every pair among thirteen peers hits the one accept set. Even a
-- legal family must fit on the wire.
private def pairs := ((List.range 8192).filter fun n =>
  ((List.range 13).filter n.testBit).length == 2).map UInt64.ofNat
#guard (Families.mk 13 (pairs.take 64) [8191]).valid
#guard !(Families.mk 13 (pairs.take 65) [8191]).valid

-- Decode each failure set separately. Check the policy against a walk
-- through the building with no calls to the mask decoder.
private def check (failed : Nat) : Bool :=
  let up := fun i => !failed.testBit i
  let present := ((List.range 6).filter up).map UInt64.ofNat
  let floor := (up 0 && up 1 && up 2) || (up 3 && up 4 && up 5)
  let pair := (up 0 && up 3) || (up 1 && up 4) || (up 2 && up 5)
  (grid.covers grid.prepares present == floor) && (grid.covers grid.accepts present == pair)

#guard (List.range 64).all check

end GridTests
