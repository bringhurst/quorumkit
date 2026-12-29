import QuorumKit.ABD

/-!
# What happens if Bob skips the second trip?

Alice posts Steve at the front desk before the power fails. Bob can
see that board from the south door. Carol can't. Predict what she reads
with and without Bob's write-back.

Run `lake env lean lean/examples/abd/Sign.lean`.
-/

open QuorumKit.ABD

private def group := Group.majority [0, 1, 2]
private def gale := Cell.initial "Gale"

private def names : Option (String × String × String) := do
  -- Only the front desk (0) has the new tag when Bob starts his read.
  let update ← singleWrite 0 0 (reserve 0 0) "Steve"
  let a ← gale.install update

  let bob := reserve 1 0
  let sign ← select group bob [⟨bob, 0, a⟩, ⟨bob, 1, gale⟩]

  -- Both readers can see the south door (1). Vary just that reply.
  let carol := reserve 2 0
  let read := fun b => select group carol [⟨carol, 1, b⟩, ⟨carol, 2, gale⟩]

  let tooSoon ← read gale

  -- Bob can leave once both desks confirm copies at least as new as his answer.
  let b ← gale.install sign.cell
  let acks := [Ack.mk bob 0 sign.cell.tag a.tag, Ack.mk bob 1 sign.cell.tag b.tag]
  guard (acknowledged group bob sign.cell.tag acks)

  let afterCopy ← read b
  return (sign.cell.value, tooSoon.cell.value, afterCopy.cell.value)

#guard names == some ("Steve", "Gale", "Steve")
#eval names
