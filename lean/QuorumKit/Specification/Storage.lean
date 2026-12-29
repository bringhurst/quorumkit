/-!
# What should Bob get after losing his receipt?

The fee for Bob's copy of Steve's file is at offset 7. The district
moves to a new host. Bob retries with the same request number. He should
get the same position back. Another charge would break the receipt contract.

A lineage names one ordered history. Children can start new histories
at a split. The old positions still name the charges in their parent.
-/

namespace QuorumKit.Specification

/-- A cache can miss a key. A writer can pause during a move. -/
def UniqueOwner {Key Owner : Type} (owns : Key → Owner → Prop) : Prop :=
  ∀ key first second, owns key first → owns key second → first = second

/-- A complete map also has an answer for every key. -/
def Covers {Key Owner : Type} (owns : Key → Owner → Prop) : Prop :=
  ∀ key, ∃ owner, owns key owner

structure Position where
  lineage : Nat
  offset : Nat
  deriving DecidableEq, Repr

structure Receipt where
  request : Nat
  position : Position
  deriving DecidableEq, Repr

/-- `requests` gives the original request, including its key and value.
`read` looks up a charge in the logical history. A reply may be lost,
delayed or sent again. The book issues the receipt once. -/
structure ReceiptBook {α : Type} (requests : Nat → Option α)
    (read : Position → Option (Nat × α)) (issued replies : List Receipt) : Prop where
  once : (issued.map Receipt.request).Nodup
  saved : ∀ ticket ∈ issued, ∃ charge,
    requests ticket.request = some charge ∧ read ticket.position = some (ticket.request, charge)
  sent : ∀ reply ∈ replies, reply ∈ issued

namespace ReceiptBook

variable {α : Type} {requests : Nat → Option α} {read : Position → Option (Nat × α)}
  {issued replies : List Receipt}

/-- Even a reply sent after the move must match the original charge. -/
theorem lookup (book : ReceiptBook requests read issued replies) {ticket : Receipt}
    (heard : ticket ∈ replies) {charge : α} (requested : requests ticket.request = some charge) :
    read ticket.position = some (ticket.request, charge) := by
  obtain ⟨original, call, saved⟩ := book.saved ticket (book.sent ticket heard)
  exact Option.some.inj (call.symm.trans requested) ▸ saved

/-- Both replies point to the same entry in the issue list. -/
theorem same_request (book : ReceiptBook requests read issued replies) {first second : Receipt}
    (heard : first ∈ replies) (again : second ∈ replies) (same : first.request = second.request) :
    first = second := by
  obtain ⟨original, found, rfl⟩ := List.mem_iff_getElem.mp (book.sent first heard)
  obtain ⟨retry, repeated, rfl⟩ := List.mem_iff_getElem.mp (book.sent second again)

  have index : original = retry := book.once.getElem_inj (hi := by simpa using found)
    (hj := by simpa using repeated) |>.mp (by simpa using same)

  subst retry
  rfl

/-- Lost replies can change how many times Bob hears from the offices. -/
theorem retry (book : ReceiptBook requests read issued replies) {ticket : Receipt}
    (found : ticket ∈ issued) : ReceiptBook requests read issued (ticket :: replies) := by
  refine ⟨book.once, book.saved, ?_⟩
  intro other heard
  rcases List.mem_cons.mp heard with rfl | old
  · exact found
  · exact book.sent other old

end ReceiptBook
end QuorumKit.Specification
