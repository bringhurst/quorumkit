import QuorumKit.BPCon.History.Consensus
import QuorumKit.HistoryChecks.Consensus

/-!
# Where did the fourth coordinator get Steve?

D approved Shirley. A and C approved Steve. B signs anything. Give D
all three approvals for Steve and lose the final votes. Can the next
coordinator find out which caption won without hearing from B?
-/

namespace HistoryTests.BPCon
open QuorumKit.BPCon QuorumKit.BPCon.History

private def registry : Roster := ⟨[0, 1, 2, 3], 1⟩
private def view : View registry := ⟨by decide, (· == 1), by decide⟩
private def applicant (x : String) := x = "Steve" ∨ x = "Shirley"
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
private def alice : Permission String := ⟨steve, blank⟩
private def bob : Permission String := ⟨shirley, blank⟩
private def both := clear (clear ac bob) alice

private theorem split : Run view applicant both := by
  have initial : Run view applicant {} := .start
  have first : Run view applicant a := (initial.step (.ask 1)).step (.promise 0 1 _ _ rfl (by decide) rfl)
  have second : Run view applicant ac := first.step (.promise 2 1 _ _ rfl (by decide) rfl)
  have pages : view.Reports ac blank := by
    intro row present honest
    simp [blank] at present
    rcases present with rfl | rfl | rfl
    · exact List.mem_cons_self
    · contradiction
    · exact List.mem_cons_self
  have left := second.step (.permit bob (.inr rfl) pages (by decide))
  exact left.step (.permit alice (.inl rfl) pages (by decide))

-- B's approval can fill either set. D still needs a third signer for Shirley.
private def d := approve both 3 shirley
private def da := approve d 0 steve
private def dac := approve da 2 steve
private def abc : List (Approval String) := [⟨0, steve⟩, ⟨1, steve⟩, ⟨2, steve⟩]
private def firstVote := vote dac 3 steve
private def decided := vote firstVote 0 steve

private theorem decision : Run view applicant decided := by
  have one : Run view applicant d := split.step (.approve 3 bob _ rfl (by decide) rfl)
  have two : Run view applicant da := one.step (.approve 0 alice _ rfl (by decide) rfl)
  have three : Run view applicant dac := two.step (.approve 2 alice _ rfl (by decide) rfl)
  have signed : view.Authentic dac.books abc := by
    intro row member honest
    simp [abc] at member
    rcases member with rfl | rfl | rfl
    · exact List.mem_cons_self
    · contradiction
    · exact List.mem_cons_self

  have castD : Step view applicant dac firstVote := .vote 3 steve abc _ rfl signed rfl
  exact (three.step castD).step (.vote 0 steve abc _ rfl (signed.keep castD) rfl)

-- B disappears. ACD send their own pages. D reports a vote for Steve
-- and an approval for Shirley. C never voted.
private def newA := promise (ask decided 2) 0 2
private def newC := promise newA 2 2
private def newD := promise newC 3 2
private def pages : Justification String :=
  ⟨[⟨0, 2, some steve, [steve]⟩, ⟨2, 2, none, [steve]⟩, ⟨3, 2, some steve, [shirley]⟩], some 1⟩
private def retry : Permission String := ⟨again, pages⟩
private def fixed := clear newD retry

example : pages.check registry 2 "Shirley" = false := by decide
example : (Justification.mk pages.reports none).check registry 2 "Shirley" = false := by decide

private theorem takeover : Run view applicant fixed := by
  have one : Run view applicant newA := (decision.step (.ask 2)).step (.promise 0 2 _ _ rfl (by decide) rfl)
  have two : Run view applicant newC := one.step (.promise 2 2 _ _ rfl (by decide) rfl)
  have three : Run view applicant newD := two.step (.promise 3 2 _ _ rfl (by decide) rfl)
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

private theorem recovered : Run view applicant done := by
  have one : Run view applicant first := takeover.step (.approve 0 retry _ rfl (by decide) rfl)
  have two : Run view applicant second := one.step (.approve 2 retry _ rfl (by decide) rfl)
  have three : Run view applicant third := two.step (.approve 3 retry _ rfl (by decide) rfl)
  have signed : view.Authentic third.books acd := by
    intro row member _
    simp [acd] at member
    rcases member with rfl | rfl | rfl <;> exact List.mem_cons_self

  have castA : Step view applicant third x := .vote 0 again acd _ rfl signed rfl
  have castC : Step view applicant x y := .vote 2 again acd _ rfl (signed.keep castA) rfl
  have castD : Step view applicant y done := .vote 3 again acd _ rfl ((signed.keep castA).keep castC) rfl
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
example : applicant again.name := recovered.validity later

-- Give the checker only the names proposed and announced.
#guard (QuorumKit.HistoryChecks.Consensus.check ["Steve", "Shirley"]
  [⟨1, steve.name⟩, ⟨2, again.name⟩]).isNone

-- The two receipts use different voters and different ballots.
example : QuorumKit.Specification.Consensus applicant [⟨"Bob", "Steve"⟩, ⟨"Alice", "Steve"⟩] := by
  apply recovered.consensus
  exact .tell (.tell .empty "Alice" _ (by decide) ⟨1, original⟩) "Bob" _ (by decide) ⟨2, later⟩

end HistoryTests.BPCon
