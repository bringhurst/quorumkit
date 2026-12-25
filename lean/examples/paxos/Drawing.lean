import QuorumKit.Paxos

/-!
# Can the second cashier pick Bo?

Five peers run a drawing. Four must promise and two must accept. A and B
accept Ada before the first cashier disappears. Leave A out of the next
prepare. Which reply keeps Ada in the drawing?
-/

open QuorumKit.Paxos

def drawing : Configuration := ⟨[1, 2, 3, 4, 5], 4, 2⟩

def takeover : Option (Vote String) := do
  let empty : Acceptor String := {}
  let saved ← empty.accept 1 ⟨1, "Ada"⟩

  -- B restarts with its disk. C, D and E have empty slots.
  let b ← saved.prepare 2
  let others ← empty.prepare 2
  let replies := [2, 3, 4, 5].map fun id =>
    Promise.mk id 2 (if id == 2 then b.accepted 1 else others.accepted 1)
  propose drawing 2 replies "Bo"

#eval takeover
example : takeover = some ⟨2, "Ada"⟩ := by decide
