import QuorumKit.Paxos

/-!
# What can go wrong in the drawing?

Try a lost promise, a duplicate receipt and a prepare quorum that can
miss both votes. Each example isolates the rule that stops the mistake.
-/

namespace PaxosTests

open QuorumKit.Paxos

private def group := Configuration.majority [1, 2, 3]
private def ada : Vote String := ⟨3, "Ada"⟩
private def bo : Vote String := ⟨3, "Bo"⟩
private def empty : Acceptor String := {}

-- A delayed request cannot undo a promise. Forget the disk and it succeeds.
example : ((empty.prepare 5).bind (·.accept 1 ada)).isSome = false := by decide
example : (empty.accept 1 ada).isSome = true := by decide
example : (empty.accept 1 ⟨0, "Ada"⟩).isSome = false := by decide

-- One ballot covers two slots. Retries of a slot keep its value.
private def twoSlots := do
  let a ← empty.accept 1 ada
  let b ← a.accept 1 ada
  b.accept 2 bo

example : (twoSlots.bind (·.accepted 1)) = some ada := by decide
example : (twoSlots.bind (·.accepted 2)) = some bo := by decide
example : (twoSlots.bind (·.accept 1 bo)).isSome = false := by decide
example : (twoSlots.bind (·.accept 3 ⟨2, "Bo"⟩)).isSome = false := by decide

-- Delivery order cannot promote the older vote. A peer outside the group has no vote.
private def replies : List (Promise String) := [⟨1, 5, some ada⟩, ⟨2, 5, some ⟨1, "Bo"⟩⟩]
example : propose group 5 replies "Steve" = some ⟨5, "Ada"⟩ := by decide
example : propose group 5 replies.reverse "Steve" = some ⟨5, "Ada"⟩ := by decide
example : propose group 5 [⟨1, 5, none⟩, ⟨1, 5, none⟩] "Steve" = none := by decide
example : propose group 6 replies "Steve" = none := by decide
example : propose group 5 (⟨4, 5, some ⟨4, "Bo"⟩⟩ :: replies) "Steve" = none := by decide

-- A and B suffice. A third row still has to tell a possible story.
example : propose group 5 (⟨1, 5, none⟩ :: replies) "Steve" = none := by decide
example : propose group 5 (⟨3, 5, some ⟨0, "Bo"⟩⟩ :: replies) "Steve" = none := by decide
example : propose group 5 (⟨3, 5, some ⟨5, "Bo"⟩⟩ :: replies) "Steve" = none := by decide
example : propose group 5 (⟨3, 5, some ⟨6, "Bo"⟩⟩ :: replies) "Steve" = none := by decide

example : learned group ada [(1, ada), (1, ada), (4, ada), (2, bo), (3, ⟨5, "Ada"⟩)] = false := by decide
example : learned group ada [(1, ada), (2, ada)] = true := by decide

-- With 3/2, CDE can miss both votes from AB. All five possible 4/2 takeovers intersect AB.
private def broken : Configuration := ⟨[1, 2, 3, 4, 5], 3, 2⟩
example : broken.count [3, 4, 5] = 3 ∧ broken.count [1, 2] = 2 ∧ broken.valid = false := by decide
example : ({ broken with prepareCount := 4 }).valid = true := by decide
example : ({ broken with prepareCount := 5, acceptCount := 1 }).valid = true := by decide
example : (Configuration.majority [1, 1, 2]).valid = false := by decide

end PaxosTests
