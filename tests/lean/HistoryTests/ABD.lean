import QuorumKit.ABD
import QuorumKit.ABD.History

/-!
# What does Bob need before he can announce Steve?

Ask A and B. Neither a repeated answer nor one left over from a prior
query can turn one server into a majority. A newer name on disk can
still acknowledge Bob's write-back.
-/

namespace HistoryTests.ABD
open QuorumKit.ABD

private def group := Group.majority [0, 1, 2]
private def id := reserve 1 0
private def gale := Cell.initial "Gale"
private def steve : Cell String := ⟨⟨1, 0⟩, "Steve"⟩
private def shirley : Cell String := ⟨⟨2, 0⟩, "Shirley"⟩
private def a : Report String := ⟨id, 0, steve⟩
private def b : Report String := ⟨id, 1, gale⟩

#guard !(Group.mk [0, 1, 2, 3, 4] 3 2).valid
#guard (Group.mk [0, 1, 2, 3, 4] 4 2).valid
#guard !(Group.majority [0, 0, 1]).valid
#guard !(Group.majority []).valid
#guard singleWrite 0 0 id "Bob" == none
#guard select group id [a, a] == none
#guard select group id [a, { b with peer := 3 }] == none
#guard select group id [a, { b with request := reserve 1 1 }] == none
#guard select group id [b, a] == some a

#guard gale.install steve == some steve
#guard shirley.install steve == some shirley
#guard steve.install steve == some steve
#guard steve.install { steve with value := "Shirley" } == none

private def copying := Client.queried group [a, b] (.querying id)
private def first : Ack := ⟨id, 0, steve.tag, steve.tag⟩
private def later : Ack := ⟨id, 1, steve.tag, shirley.tag⟩

#guard copying == .copying id steve
#guard Client.queried group [a, { b with cell := shirley }] copying == copying
#guard Client.propagated group [first, first] copying == copying
#guard Client.propagated group [first, { later with requested := gale.tag }] copying == copying
#guard Client.propagated group [first, { later with saved := gale.tag }] copying == copying
#guard Client.propagated group [first, later] copying == .finished steve

-- One reply can ask Bob to wait. A bad reply must stop him now.
private def query := Native.select 3 2 2 1 1
private def copyStatus := Native.acknowledged 3 2 2 1 1 1 0
private def report := Native.report 0 1 1 1 0

#guard query #[report] == 3
#guard query #[report, Native.report 1 1 1 0 0] == 0
#guard query #[Native.report 0 1 2 1 0] > 3
#guard query #[Native.report 3 1 1 1 0] > 3
#guard query #[report, report] > 3

#guard copyStatus #[first] == 2
#guard copyStatus #[first, later] == 0
#guard copyStatus #[{ first with request := reserve 1 1 }] == 1
#guard copyStatus #[{ first with requested := gale.tag }] == 1
#guard copyStatus #[{ first with saved := gale.tag }] == 1
#guard copyStatus #[first, first] == 1

-- Each reply must show the same tag and value. A late agreement cannot
-- replace a candidate that Bob has already started copying.
private def agrees := { b with cell := steve }
private def quick (g : Group) (reports : List (Report String)) :=
  Client.queryWithCopies g reports (.querying id)

#guard quick group [a, agrees] == .finished steve
#guard quick group [a, b] == copying
#guard quick group [a, a] == .querying id
#guard quick group [a, { agrees with request := reserve 1 1 }] == .querying id
#guard quick group [a, { agrees with cell := { steve with value := "Gale" } }] == copying
#guard quick group [a, { agrees with cell := { steve with tag := gale.tag } }] == copying
#guard Client.queryWithCopies group [a, agrees] copying == copying

-- A query of two intersects every propagation of four. Two matching
-- reports alone cannot protect the next query of two.
private def five : Group := ⟨[0, 1, 2, 3, 4], 2, 4⟩
private def fourCopies := [a, agrees, { a with peer := 2 }, { a with peer := 3 }]

#guard quick five [a, agrees] == copying
#guard quick five fourCopies == .finished steve
#guard quick five (fourCopies ++ [{ a with peer := 4, cell := shirley }]) == .copying id shirley
#guard quick { five with queries := 4, propagations := 2 } [a, agrees] == .querying id

open QuorumKit.Specification.AtomicRegister

private def alice : Call String := ⟨0, 0, .write "Steve" none⟩
private def bob : Call String := ⟨1, 1, .read (some (2, "Steve"))⟩
private def carol : Call String := ⟨2, 3, .read (some (4, "Gale"))⟩

/-- No placement of Alice's pending write can explain both answers. -/
example : ¬ Linearizable "Gale" [alice, bob, carol] := by
  rintro ⟨_, ⟨order⟩⟩
  have firstRead := order.reads bob (by simp) 2 "Steve" rfl
  have secondRead := order.reads carol (by simp) 4 "Gale" rfl
  have later := order.realTime bob (order.complete bob (by simp) rfl)
    carol (order.complete carol (by simp) rfl) ⟨2, rfl, by decide⟩

  rcases firstRead with ⟨wrong, _⟩ | ⟨w, kept, wrote, before, _⟩
  · contradiction
  rcases secondRead with ⟨_, unchanged⟩ | ⟨v, included, writesGale, _⟩
  · exact unchanged w kept ⟨_, wrote⟩ (order.transitive before later)
  · have member := order.included v included
    simp only [List.mem_cons, List.not_mem_nil, or_false] at member
    rcases member with rfl | rfl | rfl <;> simp [Call.Writes, alice, bob, carol] at writesGale

end HistoryTests.ABD
