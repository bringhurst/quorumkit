import QuorumKit.HistoryChecks.ReplicatedLog
import QuorumKit.Zab.History

/-!
# Can a late ACK print the wrong page?

C still has an ACK for counter 1 in epoch 6. Try using it in epoch 7.
Then let B and C save the page before A finishes its own write.
-/

namespace HistoryTests.Zab
open QuorumKit.Zab QuorumKit.Zab.History

private def press : Epoch := ⟨7, 1, [1, 2, 3]⟩
private def page : Transaction String := ⟨⟨7, 1⟩, "Insert"⟩
private def name : Transaction String := ⟨⟨7, 2⟩, "Steve"⟩
private def both : Leader press String := ⟨[page.value, name.value], 0⟩
private def empty : Follower press String := {}
private def saved : Follower press String := ⟨[page.value], 0⟩
private def b : Ack := ⟨2, page.id⟩
private def c : Ack := ⟨3, page.id⟩

-- No voter list can give one printer two seats. The primary needs a seat too.
#guard !(Epoch.mk 7 1 [1, 2, 2]).valid
#guard !(Epoch.mk 7 1 [2, 3]).valid
#guard !(Epoch.mk 7 1 []).valid
#guard !(Epoch.mk 0 1 [1]).valid
#guard !(Zxid.mk 7 0).valid
#guard (Zxid.mk 0x7fffffff 0xfffffffe).valid
#guard !(Zxid.mk 0x80000000 1).valid
#guard !(Zxid.mk 7 0xffffffff).valid

-- Wrong sender, nonvoter, stale epoch, gap and repeat.
#guard (empty.accept 2 3 page).isNone
#guard (empty.accept 4 1 page).isNone
#guard (empty.accept 2 1 ⟨⟨6, 1⟩, "Old page"⟩).isNone
#guard (empty.accept 2 1 name).isNone
#guard (saved.accept 2 1 page).isNone
#guard saved.accept 2 1 name == some (⟨["Insert", "Steve"], 0⟩, ⟨2, name.id⟩)

-- A's own disk counts only after its save. The first two ACKs must name the page.
#guard (both.commit [b, b]).isNone
#guard (both.commit [b, ⟨4, page.id⟩]).isNone
#guard (both.commit [b, ⟨3, ⟨6, 1⟩⟩]).isNone
#guard (both.commit [b, ⟨3, name.id⟩]).isNone
#guard (both.commit [⟨2, name.id⟩, ⟨3, name.id⟩]).isNone
#guard (both.commit [b, b, c]).isSome
#guard (({} : Leader press String).commit [b, c]).isNone
#guard ((Leader.mk (e := press) ["Insert"] 1).commit [⟨2, name.id⟩, ⟨3, name.id⟩]).isNone

#guard (empty.deliver 1 page.id).isNone
#guard (saved.deliver 3 page.id).isNone
#guard (saved.deliver 1 ⟨6, 1⟩).isNone
#guard ((Follower.mk (e := press) ["Insert", "Steve"] 0).deliver 1 name.id).isNone
#guard ((Follower.mk (e := press) ["Insert", "Steve"] 1).deliver 1 page.id).isNone

private def issued : World press String := { leader := ⟨[page.value], 0⟩, proposals := [page] }
private def atB := issued.save 2 saved b
private def atC := atB.save 3 saved c
private def committed := { atC with leader := ⟨[page.value], 1⟩, notices := [page.id] }
private def done := committed.print 2 ⟨[page.value], 1⟩ page.value

private theorem printed : Run done := by
  have start : Run ({} : World press String) := .start (by decide)
  have proposed : Run issued := .issue start page.value rfl
  have second : Run atB := .save proposed 2 page List.mem_cons_self rfl
  have third : Run atC := .save second 3 page List.mem_cons_self rfl

  have quorum : Run committed := .commit third [c, b] (fun _ member => member) rfl
  exact .deliver quorum 2 page.id List.mem_cons_self rfl

example : QuorumKit.Specification.PrefixAgreement [[], ["Insert"], []] :=
  printed.prefix_agreement [1, 2, 3]

-- Replay each printer's output without the votes or epoch.
#guard (QuorumKit.HistoryChecks.ReplicatedLog.check
  ([1, 2, 3].map fun peer => ⟨peer, done.printed peer⟩)).isNone

-- A has no copy. Both witnesses must come from the other two printers.
example : ∃ voters : Peer → Bool, QuorumKit.Foundation.hasMajority press.voters voters ∧
    ∀ p, voters p → ["Insert"] <+: (done.copies p).saved :=
  printed.durable (by decide)

end HistoryTests.Zab
