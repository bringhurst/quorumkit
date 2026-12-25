import QuorumKit.Paxos.Families

/-!
# Does losing two cashiers close the shop?

Compare a failed column with a failed floor. Ask separately whether a
cashier can start a ballot and whether one can finish a sale.
-/

open QuorumKit.Paxos

-- A is bit zero. ABC is 1 + 2 + 4. AD is 1 + 8.
private def shop : Families := ⟨6, [7, 56], [9, 18, 36]⟩

private def report (closed : String) (openDoors : List Peer) : IO Unit := do
  let prepare := shop.covers shop.prepares openDoors
  let accept := shop.covers shop.accepts openDoors
  IO.println s!"Closed {closed}: prepare={prepare} accept={accept}"

def main : IO Unit := do
  unless shop.valid do throw (IO.userError "Check the voting sets")
  report "AD" [1, 2, 4, 5]
  report "AB" [2, 3, 4, 5]
  report "ABC" [3, 4, 5]

  let ada : Vote String := ⟨1, "Ada"⟩
  unless shop.learned ada [(1, ada), (4, ada)] do throw (IO.userError "Missing column BE")

  let replies := [⟨3, 2, none⟩, ⟨4, 2, some ada⟩, ⟨5, 2, none⟩]
  IO.println (repr (shop.propose 2 replies "Bo"))
