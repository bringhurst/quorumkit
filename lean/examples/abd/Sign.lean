import QuorumKit.ABD

/-!
# What happens if Bo skips the second trip?

Ada loses power after changing one copy of the Moon sign. Bo asks A
and B. Charlie asks B and C. Predict Charlie's answer before and after
Bo writes his answer back to B. Run `lake env lean lean/examples/abd/Sign.lean`.
-/

open QuorumKit.ABD

private def shop := Group.majority [0, 1, 2]
private def moon := Cell.initial "Moon"

private def names : Option (String × String × String) := do
  let order ← singleWrite 0 0 (reserve 0 0) "Steve"
  let a ← moon.install order

  let bo := reserve 1 0
  let sign ← select shop bo [⟨bo, 0, a⟩, ⟨bo, 1, moon⟩]
  let charlie := reserve 2 0
  let read := fun b => select shop charlie [⟨charlie, 1, b⟩, ⟨charlie, 2, moon⟩]

  let tooSoon ← read moon
  let b ← moon.install sign.cell
  let acks := [Ack.mk bo 0 sign.cell.tag a.tag, Ack.mk bo 1 sign.cell.tag b.tag]
  guard (acknowledged shop bo sign.cell.tag acks)
  let afterCopy ← read b
  return (sign.cell.value, tooSoon.cell.value, afterCopy.cell.value)

#guard names == some ("Steve", "Moon", "Steve")
#eval names
