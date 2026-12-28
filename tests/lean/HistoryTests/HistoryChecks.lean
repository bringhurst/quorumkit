import QuorumKit.HistoryChecks.Proofs.AtomicRegister

/-!
# Can a second read undo Ada's write?

Bo finishes before Charlie starts. Place Ada on either side of Bo,
after Charlie or nowhere. The other four orders reverse the two reads.
-/

namespace HistoryTests.HistoryChecks
open QuorumKit.HistoryChecks.AtomicRegister

private def ada : Record String := ⟨0, 1, .write "Steve" none⟩
private def bo : Record String := ⟨1, 2, .read (some (3, "Steve"))⟩
private def charlie (answer : String) : Record String := ⟨2, 4, .read (some (5, answer))⟩

#guard check "Moon" [ada, bo] [1, 2] == none
#guard check "Moon" [ada, bo] [2] == some ⟨0, 2, .wrongValue⟩
#guard check "Moon" [ada, bo, charlie "Steve"] [1, 2, 4] == none

private def candidates := [[2, 4], [1, 2, 4], [2, 1, 4], [2, 4, 1],
                            [4, 2], [1, 4, 2], [4, 1, 2], [4, 2, 1]]

#guard candidates.all fun order => (check "Moon" [ada, bo, charlie "Moon"] order).isSome
#guard check "Moon" [ada, bo, charlie "Moon"] [1, 2, 4] == some ⟨2, 4, .wrongValue⟩
#guard check "Moon" [ada, bo, charlie "Steve"] [1, 4, 2] == some ⟨1, 4, .latePredecessor⟩

-- A refused write with proof of no effect leaves just Bo's read.
#guard check "Moon" [bo] [2] == some ⟨0, 2, .wrongValue⟩
#guard check "Moon" [ada, bo] [1] == some ⟨1, 2, .missing⟩
#guard check "Moon" [ada, bo] [1, 1] == some ⟨1, 1, .repeated⟩
#guard check "Moon" [ada, bo] [1, 3] == some ⟨1, 3, .unknown⟩

private def pending : Record String := ⟨3, 6, .read none⟩

#guard check "Moon" [pending] [] == none
#guard check "Moon" [pending] [6] == some ⟨0, 6, .pendingRead⟩
#guard !wellFormed [ada, ada]
#guard !wellFormed [ada, { bo with session := 0 }]
#guard !wellFormed [{ bo with start := 3 }]
#guard wellFormed [bo, { pending with session := 1 }]

-- Either overlapping write can go last. Equal values still need two positions.
private def overlap (name : String) : List (Record String) :=
  [⟨0, 1, .write "Steve" (some 3)⟩, ⟨1, 2, .write name (some 4)⟩]

#guard check "Moon" (overlap "Shirley") [1, 2] == none
#guard check "Moon" (overlap "Shirley") [2, 1] == none
#guard check "Moon" (overlap "Steve") [2] == some ⟨1, 1, .missing⟩
#guard check "Moon" (overlap "Steve") [2, 1] == none

example : QuorumKit.Specification.AtomicRegister.Linearizable "Moon" ([ada, bo].map decode) :=
  linearizable (order := [1, 2]) (by decide)

end HistoryTests.HistoryChecks
