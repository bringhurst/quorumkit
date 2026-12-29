import QuorumKit.Specification.AppendResults
import QuorumKit.Specification.ReplicatedLog
import QuorumKit.Specification.Storage

/-!
# What can a caller rely on after an append?

An append has a request ID, bytes and a permanent position. Count offsets
from zero in the original log. `start` is the first offset still open to
readers. Expiration changes access to old records. The saved result for a
request ID lasts for the life of the log.
-/

namespace QuorumKit.Specification

/-- The history includes expired records. Each entry pairs a request ID
with its payload. A successful read gives the caller just the payloads.
The two arguments of `reads` are the next unread offset and record limit. -/
structure LogView (Value : Type) where
  log : Nat
  start : Nat
  history : List (Nat × Value)
  lookup : Nat → Value → Option Position
  reads : Nat → Nat → List Value → Prop
  expired : Nat → Nat → Prop

/-- Compare the view when the service saved the result with any later
view. The caller may never have heard the first reply. A different
payload must never recover a position under that request ID. -/
structure AppendGuarantee {Value : Type} (saved : AppendResult) (payload : Value)
    (issued later : LogView Value) : Prop where
  origin : issued.log = saved.position.lineage ∧ later.log = saved.position.lineage
  committed : issued.history[saved.position.offset]? = some (saved.request, payload)
  extendsLog : issued.history <+: later.history
  advances : issued.start ≤ later.start
  retry : ∀ bytes pos, later.lookup saved.request bytes = some pos ↔
    bytes = payload ∧ pos = saved.position
  read : ∀ offset count page, later.reads offset count page →
    ∀ i < count, offset + i = saved.position.offset → page[i]? = some payload
  expires : ∀ start, later.expired saved.position.offset start ↔
    saved.position.offset < later.start ∧ start = later.start

namespace AppendGuarantee

variable {Value : Type} {saved : AppendResult} {payload : Value} {issued later : LogView Value}

/-- A commit, a snapshot and a subsequent read can all expose prefixes
of the same history. This argument says nothing about freshness. -/
theorem agreement (ok : AppendGuarantee saved payload issued later) :
    PrefixAgreement [issued.history, later.history] := by
  intro a left b right
  simp only [List.mem_cons, List.not_mem_nil, or_false] at left right
  rcases left with rfl | rfl <;> rcases right with rfl | rfl <;> simp [ok.extendsLog]

/-- At an offset the two views share, the request ID and payload agree.
This still holds after the consumer can no longer open the old data. -/
theorem permanent (ok : AppendGuarantee saved payload issued later) :
    AppendResults.Matches saved.position.offset (saved.request, payload) later.history := by
  intro actual found
  exact ok.agreement.entries_agree (a := later.history) (b := issued.history)
    (by simp) (by simp) found ok.committed

end AppendGuarantee
end QuorumKit.Specification
