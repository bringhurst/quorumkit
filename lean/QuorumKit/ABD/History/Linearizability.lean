import QuorumKit.ABD.History.Disk
import QuorumKit.ABD.History.Order
import QuorumKit.ABD.History.Read

/-!
# Can we account for every caller's answer?

Alice's write reaches just A. Bob reads A and B, copies Steve and goes home.
An explanation of Bob's receipt has to include Alice's unfinished write.
Keep every write that obtained a tag. One writer can order its own
writes from its durable counter. Two writers need to ask the servers
what came before. See Lynch and Shvartsman, §§4.1–4.2.
-/

namespace QuorumKit.ABD.History.Trace
open Specification.AtomicRegister

variable {α : Type} (log : Trace α)

/-- Each completed call has its own acknowledgments. Their disk observations
occurred during the call, including replies sent before a server restarted. -/
def Saved (op : Call α) (finish : Nat) : Prop :=
  ∃ id acks, acknowledged log.group id (log.tag op) acks = true ∧
    ∀ a ∈ acks, ∃ t, op.start ≤ t ∧ t ≤ finish ∧ (log.disk t a.peer).tag = a.saved

/-- Fixed group and writer policy with honest replies. Calls can be left
pending and writes can escape before the caller hears back. No deadline
or delivery assumption is needed for safety. -/
structure Execution [DecidableEq α] extends log.Durable where
  wellFormed : WellFormed log.calls
  writes : ∀ w ∈ log.calls, ∀ value finish, w.access = .write value (some finish) →
    ∃ i, i < finish ∧ log.Issued w i
  reads : ∀ r ∈ log.calls, ∀ finish value, r.access = .read (some (finish, value)) →
    ∃ id, log.Queried r finish id ⟨log.tag r, value⟩
  saved : ∀ op ∈ log.calls, ∀ t, op.finish = some t → log.Saved op t

/-- Finishing these pending writes is allowed. A crash before reservation
has no effect on any other caller. -/
def Kept (op : Call α) : Prop :=
  op ∈ log.calls ∧ (op.finish.isSome = true ∨ ∃ i, log.Issued op i)

variable {log} [DecidableEq α] (run : log.Execution)
include run

private theorem kept_write {w : Call α} (kept : log.Kept w) (written : ∃ x, w.Writes x) :
    ∃ i, log.Issued w i := by
  rcases kept with ⟨member, finished | allocated⟩
  · obtain ⟨value, reply, access⟩ := written
    cases reply with
    | none => simp [Call.finish, access] at finished
    | some t =>
      obtain ⟨i, _, issue⟩ := run.writes w member value t access
      exact ⟨i, issue⟩
  · exact allocated

private theorem read_origin {r : Call α} (member : r ∈ log.calls) {t value}
    (answer : r.access = .read (some (t, value))) : log.Origin t ⟨log.tag r, value⟩ := by
  obtain ⟨_, _, best, chosen, result, reports⟩ := run.reads r member t value answer
  obtain ⟨s, _, prior, disk⟩ := reports best (selected chosen).2.1
  rw [← result, ← disk]
  rcases provenance run.toDurable s best.peer with initial | ⟨w, i, before, issue, wrote, tag⟩
  · exact Or.inl initial
  · exact Or.inr ⟨w, i, by omega, issue, wrote, tag⟩

/-- An observed tag came from a reservation made before completion. Even
if that write is still pending, the next reservation will surpass it. -/
private theorem below_counter {a : Call α} (member : a ∈ log.calls) {t p : Nat}
    (done : a.finish = some t) (single : log.writers = .single p) :
    (log.tag a).counter ≤ log.reserved t p := by
  have earlier : ∀ w i, i < t → log.Issued w i → (log.tag w).counter ≤ log.reserved t p := by
    intro w i lt issue
    obtain ⟨_, basis, _⟩ := issue.fresh
    simp only [Basis, single] at basis
    rw [← issue.stored, basis.1]
    exact reserved_mono run.toDurable p lt

  cases kind : a.access with
  | write value reply =>
    simp only [Call.finish, kind] at done
    obtain ⟨i, before, issue⟩ := run.writes a member value t (by rw [kind, done])
    exact earlier a i before issue
  | read reply =>
    cases reply with
    | none => simp [Call.finish, kind] at done
    | some pair =>
      obtain ⟨s, value⟩ := pair
      simp only [Call.finish, kind, Option.map_some, Option.some.injEq] at done
      subst s
      rcases read_origin run member kind with initial | ⟨w, i, before, issue, _, same⟩
      · have tag : log.tag a = Tag.initial := congrArg Cell.tag initial
        rw [tag]
        exact Nat.zero_le _
      · change log.tag w = log.tag a at same
        rw [← same]
        exact earlier w i before issue

/-- A reader and a writer can ask the same question. The answer covers
any operation that finished before this query's caller started. -/
private theorem later_query {a b : Call α} (ha : log.Kept a) (prior : a.Precedes b)
    {t id cell} (query : log.Queried b t id cell) : log.tag a ≤ cell.tag := by
  obtain ⟨s, done, before⟩ := prior
  obtain ⟨_, _, saved, disks⟩ := run.saved a ha.1 s done
  obtain ⟨_, best, chosen, result, reports⟩ := query
  rw [← result]
  apply read_after saved chosen
  intro ack acked r seen same
  obtain ⟨i, _, early, left⟩ := disks ack acked
  obtain ⟨j, late, _, right⟩ := reports r seen
  rw [← left, same, ← right]
  exact monotone run.toDurable _ (by omega)

private theorem later_read {a b : Call α} (ha : log.Kept a) (hb : log.Kept b)
    (prior : a.Precedes b) {reply} (read : b.access = .read reply) : log.tag a ≤ log.tag b := by
  obtain ⟨t, value, answer⟩ : ∃ t value, b.access = .read (some (t, value)) := by
    cases reply with
    | some pair => exact ⟨pair.1, pair.2, read⟩
    | none =>
      rcases hb.2 with finished | ⟨i, issue⟩
      · simp [Call.finish, read] at finished
      · obtain ⟨_, _, wrote⟩ := issue.writes
        simp [read] at wrote

  obtain ⟨_, query⟩ := run.reads b hb.1 t value answer
  exact later_query run ha prior query

/-- With two writers a local counter says nothing about the other door.
The reservation must advance past the highest report in this call. -/
theorem later_write {a b : Call α} (ha : log.Kept a) (hb : log.Kept b)
    (prior : a.Precedes b) (written : ∃ x, b.Writes x) : log.tag a < log.tag b := by
  obtain ⟨i, issue⟩ := kept_write run hb written
  obtain ⟨seen, basis, fresh⟩ := issue.fresh
  have next := congrArg Tag.counter fresh
  simp only [Tag.next] at next
  left

  cases policy : log.writers with
  | single p =>
    obtain ⟨t, done, before⟩ := prior
    have lower := below_counter run ha.1 done policy
    have later := reserved_mono run.toDurable p (Nat.le_trans (Nat.le_of_lt before) issue.started)
    simp only [Basis, policy] at basis
    rw [basis.1] at next
    omega
  | multi =>
    simp only [Basis, policy] at basis
    obtain ⟨_, _, _, query⟩ := basis
    have lower : log.tag a ≤ seen := later_query run ha prior query
    simp only [Tag.le_iff] at lower
    omega

/-- Every completed read has a place in a sequential history of the sign. -/
theorem linearizable : Linearizable log.initial log.calls := by
  apply Labels.linearizable
  refine {
    wellFormed := run.wellFormed
    tag := log.tag
    keep := log.Kept
    included := fun _ h => h.1
    complete := fun _ h finished => ⟨h, Or.inl finished⟩
    pending := ?_
    positive := ?_
    unique := ?_
    origin := ?_
    laterRead := fun _ ha _ hb prior _ kind => later_read run ha hb prior kind
    laterWrite := fun _ ha _ hb prior written => later_write run ha hb prior written
  }
  · intro op h pending
    rcases h.2 with finished | ⟨_, issue⟩
    · simp [pending] at finished
    · exact issue.writes
  · intro w h written
    obtain ⟨_, issue⟩ := kept_write run h written
    obtain ⟨_, _, fresh⟩ := issue.fresh
    rw [fresh]
    left
    simp [Tag.initial, Tag.next]
  · intro a ha wa b hb wb same
    obtain ⟨_, first⟩ := kept_write run ha wa
    obtain ⟨_, second⟩ := kept_write run hb wb
    exact unique_write run.toDurable first second same
  · intro r member t value answer
    rcases read_origin run member answer with initial | ⟨w, i, _, issue, wrote, tag⟩
    · exact Or.inl ⟨congrArg Cell.tag initial, congrArg Cell.value initial⟩
    · exact Or.inr ⟨w, ⟨issue.member, Or.inr ⟨i, issue⟩⟩, wrote, tag⟩

end QuorumKit.ABD.History.Trace
