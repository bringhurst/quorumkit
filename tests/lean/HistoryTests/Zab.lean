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

-- C is offline. Give B both proposals and let the primary finish its
-- own saves one by one. A zero inside the caption must survive replay.
namespace Replay

private abbrev Bytes := List UInt8
private abbrev Printer := Follower press Bytes
private abbrev Press := World press Bytes
private def sheet : Transaction Bytes := ⟨⟨7, 1⟩, [7, 0, 255]⟩
private def caption : Transaction Bytes := ⟨⟨7, 2⟩, [83, 116, 101, 118, 101, 0, 0xe9, 0xb5, 0x9d]⟩
private def edits := [sheet.value, caption.value]
private def one : Printer := ⟨[sheet.value], 0⟩
private def two : Printer := ⟨edits, 0⟩
private def proposed : Press := { leader := ⟨edits, 0⟩, proposals := [caption, sheet] }
private def atPrinter := (proposed.save 2 one ⟨2, sheet.id⟩).save 2 two ⟨2, caption.id⟩
private def atPrimary := atPrinter.save 1 one ⟨1, sheet.id⟩
private def pageReady : Press := { atPrimary with leader := ⟨edits, 1⟩, notices := [sheet.id] }
private def savedBoth := pageReady.save 1 two ⟨1, caption.id⟩
private def ready : Press := { savedBoth with leader := ⟨edits, 2⟩, notices := [caption.id, sheet.id] }
private def inserted := ready.print 2 ⟨edits, 1⟩ sheet.value
private def finished := inserted.print 2 ⟨edits, 2⟩ caption.value

#guard (atPrinter.leader.commit (atPrinter.replies ++ atPrinter.replies)).isNone
#guard (pageReady.leader.commit (pageReady.replies ++ pageReady.replies)).isNone
#guard ((ready.copies 2).deliver 1 caption.id).isNone
#guard finished.printed 2 == edits
#guard (finished.copies 3).saved.isEmpty

private theorem ordered : Run finished := by
  have start : Run ({} : Press) := .start (by decide)
  have first : Run ({ leader := ⟨[sheet.value], 0⟩, proposals := [sheet] } : Press) :=
    .issue start sheet.value rfl
  have sent : Run proposed := .issue first caption.value rfl
  have savedPageB : Run (proposed.save 2 one ⟨2, sheet.id⟩) := .save sent 2 sheet (by decide) rfl
  have savedB : Run atPrinter := .save savedPageB 2 caption (by decide) rfl

  -- The primary's ACK appears only at its own save. A's first ACK
  -- cannot form a majority for the caption, even with both copies of B's.
  have savedA : Run atPrimary := .save savedB 1 sheet (by decide) rfl
  have committedOne : Run pageReady :=
    .commit savedA [⟨1, sheet.id⟩, ⟨2, sheet.id⟩] (by simp [atPrimary, atPrinter, World.save]) rfl
  have full : Run savedBoth := .save committedOne 1 caption (by decide) rfl
  have committedBoth : Run ready :=
    .commit full [⟨2, caption.id⟩, ⟨1, caption.id⟩]
      (by simp [savedBoth, pageReady, atPrimary, atPrinter, World.save]) rfl
  have pageDone : Run inserted := .deliver committedBoth 2 sheet.id (by decide) rfl
  exact .deliver pageDone 2 caption.id (by decide) rfl

example : finished.printed 2 <+: edits := ordered.local_order 2

example : ∃ voters : Peer → Bool, QuorumKit.Foundation.hasMajority press.voters voters ∧
    ∀ p, voters p → edits <+: (finished.copies p).saved := ordered.durable (by decide)

end Replay
end HistoryTests.Zab
