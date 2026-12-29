import QuorumKit.Paxos

/-!
# What can go wrong in the drawing for the inspection berth?

Try a lost promise, a duplicate receipt and a prepare quorum that can
miss both votes. Each example isolates the rule that stops the mistake.
-/

namespace PaxosTests

open QuorumKit.Paxos

private def group := Configuration.majority [1, 2, 3]
private def alice : Vote String := ⟨3, "Alice"⟩
private def bob : Vote String := ⟨3, "Bob"⟩
private def empty : Acceptor String := {}

-- A delayed request cannot undo a promise. Forget the disk and it succeeds.
example : ((empty.prepare 5).bind (·.accept 1 alice)).isSome = false := by decide
example : (empty.accept 1 alice).isSome = true := by decide
example : (empty.accept 1 ⟨0, "Alice"⟩).isSome = false := by decide

-- One ballot covers two slots. Retries of a slot keep its value.
private def twoSlots := do
  let a ← empty.accept 1 alice
  let b ← a.accept 1 alice
  b.accept 2 bob

example : (twoSlots.bind (·.accepted 1)) = some alice := by decide
example : (twoSlots.bind (·.accepted 2)) = some bob := by decide
example : (twoSlots.bind (·.accept 1 bob)).isSome = false := by decide
example : (twoSlots.bind (·.accept 3 ⟨2, "Bob"⟩)).isSome = false := by decide

-- Delivery order cannot promote the older vote. A peer outside the group has no vote.
private def replies : List (Promise String) := [⟨1, 5, some alice⟩, ⟨2, 5, some ⟨1, "Bob"⟩⟩]
example : propose group 5 replies "Carol" = some ⟨5, "Alice"⟩ := by decide
example : propose group 5 replies.reverse "Carol" = some ⟨5, "Alice"⟩ := by decide
example : propose group 5 [⟨1, 5, none⟩, ⟨1, 5, none⟩] "Carol" = none := by decide
example : propose group 6 replies "Carol" = none := by decide
example : propose group 5 (⟨4, 5, some ⟨4, "Bob"⟩⟩ :: replies) "Carol" = none := by decide

-- A and B suffice. A third row still has to tell a possible story.
example : propose group 5 (⟨1, 5, none⟩ :: replies) "Carol" = none := by decide
example : propose group 5 (⟨3, 5, some ⟨0, "Bob"⟩⟩ :: replies) "Carol" = none := by decide
example : propose group 5 (⟨3, 5, some ⟨5, "Bob"⟩⟩ :: replies) "Carol" = none := by decide
example : propose group 5 (⟨3, 5, some ⟨6, "Bob"⟩⟩ :: replies) "Carol" = none := by decide

example : learned group alice [(1, alice), (1, alice), (4, alice), (2, bob), (3, ⟨5, "Alice"⟩)] = false := by decide
example : learned group alice [(1, alice), (2, alice)] = true := by decide

-- With 3/2, CDE can miss both votes from AB. All five possible 4/2 takeovers intersect AB.
private def broken : Configuration := ⟨[1, 2, 3, 4, 5], 3, 2⟩
example : broken.count [3, 4, 5] = 3 ∧ broken.count [1, 2] = 2 ∧ broken.valid = false := by decide
example : ({ broken with prepareCount := 4 }).valid = true := by decide
example : ({ broken with prepareCount := 5, acceptCount := 1 }).valid = true := by decide
example : (Configuration.majority [1, 1, 2]).valid = false := by decide

end PaxosTests
