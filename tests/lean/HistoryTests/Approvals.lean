import QuorumKit.BPCon.History.Certificate

/-!
# Which name can D put on the receipt?

The cashier sends D a permission for Shirley. A, B and C get Steve.
All four check the same three blank pages. Predict what D will send
when it sees the other three approvals.
-/

namespace HistoryTests.Approvals
open QuorumKit.BPCon

private def shop : Roster := ⟨[0, 1, 2, 3], 1⟩
private def steve : Choice String := ⟨1, "Steve"⟩
private def shirley : Choice String := ⟨1, "Shirley"⟩
private def blank (p : Peer) : Report String := ⟨p, 1, none, []⟩
private def pages : Justification String := ⟨[blank 0, blank 1, blank 2], none⟩
private def empty : Disk String := {}
private def first : Disk String := { floor := 1 }
private def d : Disk String := { floor := 1, approvals := [shirley] }

-- The cashier can clear either name. D has one approval to spend.
example : empty.prepare 0 1 = some (first, blank 0) := by decide
example : first.approve shop ⟨steve, pages⟩ = some { first with approvals := [steve] } := by decide
example : empty.approve shop ⟨shirley, pages⟩ = some d := by decide
example : d.approve shop ⟨steve, pages⟩ = none := by decide
example : d.approve shop ⟨shirley, pages⟩ = none := by decide
example : empty.approve shop ⟨steve, ⟨[blank 0, blank 1], none⟩⟩ = none := by decide
example : empty.approve shop ⟨⟨2, "Steve"⟩, pages⟩ = none := by decide

private def abc : List (Approval String) := [⟨0, steve⟩, ⟨1, steve⟩, ⟨2, steve⟩]
private def voted : Disk String := { d with vote := some steve }

-- The last signer must approve the same name in the same ballot.
example : d.cast shop steve [⟨0, steve⟩, ⟨1, steve⟩] = none := by decide
example : d.cast shop steve [⟨0, steve⟩, ⟨1, steve⟩, ⟨1, steve⟩] = none := by decide
example : d.cast shop steve [⟨0, steve⟩, ⟨1, steve⟩, ⟨4, steve⟩] = none := by decide
example : d.cast shop steve [⟨0, steve⟩, ⟨1, steve⟩, ⟨2, shirley⟩] = none := by decide
example : d.cast shop steve [⟨0, steve⟩, ⟨1, steve⟩, ⟨2, ⟨2, "Steve"⟩⟩] = none := by decide
example : d.cast shop steve abc = some voted := by decide
example : voted.cast shop steve abc = none := by decide
example : voted.prepare 3 1 = none := by decide

-- Run the prepare on either side of the vote. Only the first report
-- can come from a disk that already counted Steve.
private def reply : Report String := ⟨3, 2, some steve, [shirley]⟩
private def preempted : Disk String := { d with floor := 2 }

example : voted.prepare 3 2 = some ({ voted with floor := 2 }, reply) := by decide
example : d.prepare 3 2 = some (preempted, { reply with vote := none }) := by decide
example : preempted.cast shop steve abc = none := by decide
example : preempted.approve shop ⟨steve, pages⟩ = none := by decide

-- Lose the final announcements to the learner. Votes can arrive again
-- in any order. An approval cannot fill a place on this list.
#check_failure shop.learned steve abc
example : shop.learned steve [⟨0, steve⟩, ⟨1, steve⟩] = false := by decide
example : shop.learned steve [⟨0, steve⟩, ⟨1, steve⟩, ⟨3, shirley⟩] = false := by decide
example : shop.learned steve [⟨0, steve⟩, ⟨1, steve⟩, ⟨1, steve⟩] = false := by decide
example : shop.learned steve [⟨3, steve⟩, ⟨1, steve⟩, ⟨0, steve⟩] = true := by decide

-- Approve Steve twice across ballots. The next 1b must still name
-- Shirley. Nobody ever voted in this run.
private def fresh (b : Ballot) : Justification String :=
  ⟨[0, 1, 2].map (fun p => ⟨p, b, none, []⟩), none⟩
private def next : Disk String := ⟨2, none, [⟨2, "Steve"⟩, shirley]⟩
private def last : Disk String := ⟨3, none, [⟨3, "Steve"⟩, shirley]⟩

example : d.approve shop ⟨⟨2, "Steve"⟩, fresh 2⟩ = some next := by decide
example : next.approve shop ⟨⟨3, "Steve"⟩, fresh 3⟩ = some last := by decide
example : last.approve shop ⟨⟨2, "Shirley"⟩, fresh 2⟩ = none := by decide
example : last.prepare 3 4 = some ({ last with floor := 4 }, ⟨3, 4, none, [⟨3, "Steve"⟩, shirley]⟩) := by decide

-- B can sign both lists. The same honest C would have to approve
-- both names for these two sets of signatures to exist.
private def view : History.View shop := ⟨by decide, (· == 1), by decide⟩
private def bcd : List (Approval String) := [⟨1, shirley⟩, ⟨2, shirley⟩, ⟨3, shirley⟩]

example {books : Peer → History.Book String} (saved : ∀ p, History.Recorded shop p (books p))
    (left : view.Authentic books abc) (right : view.Authentic books bcd) : False := by
  have first := view.backed (x := steve) left (by decide)
  have second := view.backed (x := shirley) right (by decide)
  exact absurd (view.one_instruction saved first second rfl) (by decide)

end HistoryTests.Approvals
