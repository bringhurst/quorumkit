import QuorumKit.BPCon.History.Consensus
import QuorumKit.HistoryChecks.Consensus

/-!
# Where did the fourth cashier get Steve?

D approved Shirley. A and C approved Steve. B signs anything. Give D
all three approvals for Steve and lose the final votes. Can the next
cashier find out who owns the Moon without hearing from B?
-/

namespace HistoryTests.BPCon
open QuorumKit.BPCon QuorumKit.BPCon.History

private def shop : Roster := ⟨[0, 1, 2, 3], 1⟩
private def view : View shop := ⟨by decide, (· == 1), by decide⟩
private def customer (x : String) := x = "Steve" ∨ x = "Shirley"
private def steve : Choice String := ⟨1, "Steve"⟩
private def shirley : Choice String := ⟨1, "Shirley"⟩
private def again : Choice String := ⟨2, "Steve"⟩

private def ask (w : World String) (b : Ballot) := { w with requests := b :: w.requests }
private def clear (w : World String) (r : Permission String) := { w with cleared := r :: w.cleared }
private def promise (w : World String) (p : Peer) (b : Ballot) :=
  let disk := (w.books p).disk
  w.promise p { disk with floor := b } ⟨p, b, disk.vote, disk.approvals⟩

private def approve (w : World String) (p : Peer) (v : Choice String) :=
  w.approve p ((w.books p).disk.remember v) v

private def vote (w : World String) (p : Peer) (v : Choice String) :=
  w.vote p { (w.books p).disk with floor := v.ballot, vote := some v } v

private def a := promise (ask {} 1) 0 1
private def ac := promise a 2 1
private def blank : Justification String := ⟨[⟨0, 1, none, []⟩, ⟨1, 1, none, []⟩, ⟨2, 1, none, []⟩], none⟩
private def ada : Permission String := ⟨steve, blank⟩
private def bo : Permission String := ⟨shirley, blank⟩
private def both := clear (clear ac bo) ada

private theorem split : Run view customer both := by
  have initial : Run view customer {} := .start
  have first : Run view customer a := (initial.step (.ask 1)).step (.promise 0 1 _ _ rfl (by decide) rfl)
  have second : Run view customer ac := first.step (.promise 2 1 _ _ rfl (by decide) rfl)
  have pages : view.Reports ac blank := by
    intro row present honest
    simp [blank] at present
    rcases present with rfl | rfl | rfl
    · exact List.mem_cons_self
    · contradiction
    · exact List.mem_cons_self
  have left := second.step (.permit bo (.inr rfl) pages (by decide))
  exact left.step (.permit ada (.inl rfl) pages (by decide))

-- B's approval can fill either set. D still needs a third signer for Shirley.
private def d := approve both 3 shirley
private def da := approve d 0 steve
private def dac := approve da 2 steve
private def abc : List (Approval String) := [⟨0, steve⟩, ⟨1, steve⟩, ⟨2, steve⟩]
private def firstVote := vote dac 3 steve
private def sold := vote firstVote 0 steve

private theorem sale : Run view customer sold := by
  have one : Run view customer d := split.step (.approve 3 bo _ rfl (by decide) rfl)
  have two : Run view customer da := one.step (.approve 0 ada _ rfl (by decide) rfl)
  have three : Run view customer dac := two.step (.approve 2 ada _ rfl (by decide) rfl)
  have signed : view.Authentic dac.books abc := by
    intro row member honest
    simp [abc] at member
    rcases member with rfl | rfl | rfl
    · exact List.mem_cons_self
    · contradiction
    · exact List.mem_cons_self

  have castD : Step view customer dac firstVote := .vote 3 steve abc _ rfl signed rfl
  exact (three.step castD).step (.vote 0 steve abc _ rfl (signed.keep castD) rfl)

-- B disappears. ACD send their own pages. D reports a vote for Steve
-- and an approval for Shirley. C never voted.
private def newA := promise (ask sold 2) 0 2
private def newC := promise newA 2 2
private def newD := promise newC 3 2
private def pages : Justification String :=
  ⟨[⟨0, 2, some steve, [steve]⟩, ⟨2, 2, none, [steve]⟩, ⟨3, 2, some steve, [shirley]⟩], some 1⟩
private def retry : Permission String := ⟨again, pages⟩
private def fixed := clear newD retry

example : pages.check shop 2 "Shirley" = false := by decide
example : (Justification.mk pages.reports none).check shop 2 "Shirley" = false := by decide

private theorem takeover : Run view customer fixed := by
  have one : Run view customer newA := (sale.step (.ask 2)).step (.promise 0 2 _ _ rfl (by decide) rfl)
  have two : Run view customer newC := one.step (.promise 2 2 _ _ rfl (by decide) rfl)
  have three : Run view customer newD := two.step (.promise 3 2 _ _ rfl (by decide) rfl)
  refine three.step (.permit retry (.inl rfl) ?_ (by decide))
  intro row present _
  simp [retry, pages] at present
  rcases present with rfl | rfl | rfl <;> exact List.mem_cons_self

private def first := approve fixed 0 again
private def second := approve first 2 again
private def third := approve second 3 again
private def acd : List (Approval String) := [⟨0, again⟩, ⟨2, again⟩, ⟨3, again⟩]
private def x := vote third 0 again
private def y := vote x 2 again
private def done := vote y 3 again

private theorem recovered : Run view customer done := by
  have one : Run view customer first := takeover.step (.approve 0 retry _ rfl (by decide) rfl)
  have two : Run view customer second := one.step (.approve 2 retry _ rfl (by decide) rfl)
  have three : Run view customer third := two.step (.approve 3 retry _ rfl (by decide) rfl)
  have signed : view.Authentic third.books acd := by
    intro row member _
    simp [acd] at member
    rcases member with rfl | rfl | rfl <;> exact List.mem_cons_self

  have castA : Step view customer third x := .vote 0 again acd _ rfl signed rfl
  have castC : Step view customer x y := .vote 2 again acd _ rfl (signed.keep castA) rfl
  have castD : Step view customer y done := .vote 3 again acd _ rfl ((signed.keep castA).keep castC) rfl
  exact ((three.step castA).step castC).step castD

-- Deliver the two sets of votes to different learners. B can still
-- sign a vote for the old drawing. A and D have replaced theirs.
private theorem original : Learned view done steve := by
  refine ⟨[⟨0, steve⟩, ⟨1, steve⟩, ⟨3, steve⟩], ?_, by decide⟩
  intro row member honest
  simp at member
  rcases member with rfl | rfl | rfl
  · exact List.mem_cons_of_mem _ List.mem_cons_self
  · contradiction
  · exact List.mem_cons_of_mem _ List.mem_cons_self

private theorem later : Learned view done again := by
  refine ⟨[⟨0, again⟩, ⟨2, again⟩, ⟨3, again⟩], ?_, by decide⟩
  intro row member _
  simp at member
  rcases member with rfl | rfl | rfl <;> exact List.mem_cons_self

example : steve.name = again.name := recovered.agreement original later
example : customer again.name := recovered.validity later

-- Give the checker only the names proposed and announced.
#guard (QuorumKit.HistoryChecks.Consensus.check ["Steve", "Shirley"]
  [⟨1, steve.name⟩, ⟨2, again.name⟩]).isNone

-- The two receipts use different voters and different ballots.
example : QuorumKit.Specification.Consensus customer [⟨"Bo", "Steve"⟩, ⟨"Ada", "Steve"⟩] := by
  apply recovered.consensus
  exact .tell (.tell .empty "Ada" _ (by decide) ⟨1, original⟩) "Bo" _ (by decide) ⟨2, later⟩

end HistoryTests.BPCon
