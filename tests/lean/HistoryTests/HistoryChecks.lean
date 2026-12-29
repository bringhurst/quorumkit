import QuorumKit.HistoryChecks.Proofs.AtomicRegister

/-!
# Can a second read undo Alice's notice?

Bob finishes before Carol starts. Place Alice on either side of Bob,
after Carol or nowhere. The other four orders reverse the two reads.
-/

namespace HistoryTests.HistoryChecks
open QuorumKit.HistoryChecks.AtomicRegister

private def alice : Record String := ⟨0, 1, .write "Steve" none⟩
private def bob : Record String := ⟨1, 2, .read (some (3, "Steve"))⟩
private def carol (answer : String) : Record String := ⟨2, 4, .read (some (5, answer))⟩

#guard check "Gale" [alice, bob] [1, 2] == none
#guard check "Gale" [alice, bob] [2] == some ⟨0, 2, .wrongValue⟩
#guard check "Gale" [alice, bob, carol "Steve"] [1, 2, 4] == none

private def candidates := [[2, 4], [1, 2, 4], [2, 1, 4], [2, 4, 1],
                            [4, 2], [1, 4, 2], [4, 1, 2], [4, 2, 1]]

#guard candidates.all fun order => (check "Gale" [alice, bob, carol "Gale"] order).isSome
#guard check "Gale" [alice, bob, carol "Gale"] [1, 2, 4] == some ⟨2, 4, .wrongValue⟩
#guard check "Gale" [alice, bob, carol "Steve"] [1, 4, 2] == some ⟨1, 4, .latePredecessor⟩

-- A refused write with proof of no effect leaves just Bob's read.
#guard check "Gale" [bob] [2] == some ⟨0, 2, .wrongValue⟩
#guard check "Gale" [alice, bob] [1] == some ⟨1, 2, .missing⟩
#guard check "Gale" [alice, bob] [1, 1] == some ⟨1, 1, .repeated⟩
#guard check "Gale" [alice, bob] [1, 3] == some ⟨1, 3, .unknown⟩

private def pending : Record String := ⟨3, 6, .read none⟩

#guard check "Gale" [pending] [] == none
#guard check "Gale" [pending] [6] == some ⟨0, 6, .pendingRead⟩
#guard !wellFormed [alice, alice]
#guard !wellFormed [alice, { bob with session := 0 }]
#guard !wellFormed [{ bob with start := 3 }]
#guard wellFormed [bob, { pending with session := 1 }]

-- Either overlapping write can go last. Equal values still need two positions.
private def overlap (name : String) : List (Record String) :=
  [⟨0, 1, .write "Steve" (some 3)⟩, ⟨1, 2, .write name (some 4)⟩]

#guard check "Gale" (overlap "Shirley") [1, 2] == none
#guard check "Gale" (overlap "Shirley") [2, 1] == none
#guard check "Gale" (overlap "Steve") [2] == some ⟨1, 1, .missing⟩
#guard check "Gale" (overlap "Steve") [2, 1] == none

example : QuorumKit.Specification.AtomicRegister.Linearizable "Gale" ([alice, bob].map decode) :=
  linearizable (order := [1, 2]) (by decide)

end HistoryTests.HistoryChecks
