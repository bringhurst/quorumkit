/-!
# What should a retry return after a lost reply?

A client retries an append after the log moves to a new host. Both
replies must name the same position. The service saves one result for
each request number.

A lineage names one ordered history. Children can start new histories
at a split. The old positions still name the records in their parent.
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

structure AppendResult where
  request : Nat
  position : Position
  deriving DecidableEq, Repr

/-- `requests` gives the original request, including its key and value.
`read` looks up a record in the logical history. A reply may be lost,
delayed or sent again. Each result enters the table once. -/
structure SavedResults {α : Type} (requests : Nat → Option α)
    (read : Position → Option (Nat × α)) (issued replies : List AppendResult) : Prop where
  once : (issued.map AppendResult.request).Nodup
  saved : ∀ result ∈ issued, ∃ record,
    requests result.request = some record ∧ read result.position = some (result.request, record)
  sent : ∀ reply ∈ replies, reply ∈ issued

namespace SavedResults

variable {α : Type} {requests : Nat → Option α} {read : Position → Option (Nat × α)}
  {issued replies : List AppendResult}

/-- Even a reply sent after the move must match the original record. -/
theorem lookup (book : SavedResults requests read issued replies) {reply : AppendResult}
    (heard : reply ∈ replies) {record : α} (requested : requests reply.request = some record) :
    read reply.position = some (reply.request, record) := by
  obtain ⟨original, call, saved⟩ := book.saved reply (book.sent reply heard)
  exact Option.some.inj (call.symm.trans requested) ▸ saved

/-- Both replies point to the same saved result. -/
theorem same_request (book : SavedResults requests read issued replies) {first second : AppendResult}
    (heard : first ∈ replies) (again : second ∈ replies) (same : first.request = second.request) :
    first = second := by
  obtain ⟨original, found, rfl⟩ := List.mem_iff_getElem.mp (book.sent first heard)
  obtain ⟨retry, repeated, rfl⟩ := List.mem_iff_getElem.mp (book.sent second again)

  -- Each request occurs once in the table, so the two lookups found the same row.
  have index : original = retry := book.once.getElem_inj (hi := by simpa using found)
    (hj := by simpa using repeated) |>.mp (by simpa using same)

  subst retry
  rfl

/-- The client can hear the same result again after a timeout. -/
theorem retry (book : SavedResults requests read issued replies) {result : AppendResult}
    (found : result ∈ issued) : SavedResults requests read issued (result :: replies) := by
  refine ⟨book.once, book.saved, ?_⟩
  intro other heard
  rcases List.mem_cons.mp heard with rfl | old
  · exact found
  · exact book.sent other old

end SavedResults
end QuorumKit.Specification
