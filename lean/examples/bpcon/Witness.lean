import QuorumKit.BPCon.Acceptor

/-!
# Why ask C? C never voted.

A, B and D voted for Steve. B took the receipt home. Ask A, C and D
for a new ballot. Predict which name they can clear. Then erase C's
approval for Steve and try again.

See Lamport, *Byzantizing Paxos by Refinement*, §5, BP3c (b′).
-/

open QuorumKit.BPCon

private def registry : Roster := ⟨[0, 1, 2, 3], 1⟩
private def steve : Choice String := ⟨1, "Steve"⟩
private def shirley : Choice String := ⟨1, "Shirley"⟩

-- A and D saw the three approvals from A, B and C. D had already
-- approved Shirley. Each disk keeps its own approval and last vote.
private def a : Disk String := ⟨1, some steve, [steve]⟩
private def c : Disk String := ⟨1, none, [steve]⟩
private def d : Disk String := ⟨1, some steve, [shirley]⟩

private def canClear (middle : Disk String) (name : String) : Bool := Id.run do
  let some (_, first) := a.prepare 0 2 | return false
  let some (_, second) := middle.prepare 2 2 | return false
  let some (_, last) := d.prepare 3 2 | return false

  let pages : Justification String := ⟨[first, second, last], some 1⟩
  return pages.check registry 2 name

private def lost : Disk String := { c with approvals := [] }

#guard canClear c "Steve"
#guard !canClear c "Shirley"
#guard !canClear lost "Steve"

def main : IO Unit := do
  IO.println s!"Steve: {canClear c "Steve"}"
  IO.println s!"Shirley: {canClear c "Shirley"}"
  IO.println s!"Steve after C forgets: {canClear lost "Steve"}"
