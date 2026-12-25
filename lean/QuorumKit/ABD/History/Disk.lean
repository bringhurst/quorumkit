import QuorumKit.ABD.Client
import QuorumKit.Specification.AtomicRegister

/-!
# Can a copied name outlive the writer?

The writer reserves seven and sends Steve to A. Bo copies it to B.
B restarts. Follow that copy back to A and then to the reservation.
Each hop visits an earlier event, including hops through a stale packet.
-/

namespace QuorumKit.ABD.History
open Specification.AtomicRegister

/-- A durable observation at time `t` describes the disk after `t` events.
An event at `t` can change the observation at `t + 1`. A crash leaves
the last complete image in place. -/
structure Trace (α : Type) where
  initial : α
  group : Group
  writers : Writers
  calls : List (Call α)
  tag : Call α → Tag
  disk : Nat → Nat → Cell α
  reserved : Nat → Nat → Nat
  owner : Nat → Option (Call α)

namespace Trace
variable {α : Type} (log : Trace α)

/-- A query uses one request and reports from this call. Writers query
before reserving. Readers need enough durable copies of the selected pair. -/
def Queried (op : Call α) (untilTime : Nat) (id : Request) (cell : Cell α) : Prop :=
  ∃ answers best, select log.group id answers = some best ∧ best.cell = cell ∧
    ∀ r ∈ answers, ∃ t, op.start ≤ t ∧ t ≤ untilTime ∧ log.disk t r.peer = r.cell

/-- A single writer starts with its own durable counter. With several
writers, a query also puts a floor under the next reservation. -/
def Basis (w : Call α) (t : Nat) (seen : Tag) : Prop :=
  match log.writers with
  | .single peer => (log.tag w).writer = peer ∧ seen = Tag.initial
  | .multi => ∃ id value, id.owner = (log.tag w).writer ∧ log.Queried w t id ⟨seen, value⟩

/-- The writer saves its new counter before any copy of this pair can escape.
The event identifies the call even if the response is lost. -/
structure Issued (w : Call α) (t : Nat) : Prop where
  member : w ∈ log.calls
  started : w.start ≤ t
  assigned : log.owner t = some w
  writes : ∃ value, w.Writes value
  eligible : (log.tag w).writer ∈ log.group.peers
  fresh : ∃ seen, log.Basis w t seen ∧
    log.tag w = Tag.next seen (log.reserved t (log.tag w).writer) (log.tag w).writer
  stored : log.reserved (t + 1) (log.tag w).writer = (log.tag w).counter

/-- A successful multi-writer allocation and the host's save give the
same reservation evidence used to trace a late copy. -/
theorem issue_multi {w : Call α} {t : Nat} {id : Request} {value : α}
    {answers : List (Report α)} (mode : log.writers = .multi)
    (member : w ∈ log.calls) (started : w.start ≤ t) (assigned : log.owner t = some w)
    (writes : w.Writes value)
    (reports : ∀ r ∈ answers, ∃ s, w.start ≤ s ∧ s ≤ t ∧ log.disk s r.peer = r.cell)
    (allocated : multiWrite log.group id (log.reserved t id.owner) value answers =
      some ⟨log.tag w, value⟩)
    (saved : log.reserved (t + 1) id.owner = (log.tag w).counter) : log.Issued w t := by
  unfold multiWrite at allocated
  split at allocated
  · rename_i eligible
    obtain ⟨best, chosen, result⟩ := Option.map_eq_some_iff.mp allocated
    have tag := congrArg Cell.tag result
    have writer : id.owner = (log.tag w).writer := congrArg Tag.writer tag
    refine ⟨member, started, assigned, ⟨value, writes⟩, ?_, ?_, ?_⟩
    · rw [← writer]
      exact List.contains_iff_mem.mp eligible
    · refine ⟨best.cell.tag, ?_, ?_⟩
      · simp only [Basis, mode]
        exact ⟨id, best.cell.value, writer, answers, best, chosen, rfl, reports⟩
      · rw [← writer]
        exact tag.symm
    · rwa [← writer]
  · contradiction

def Origin (t : Nat) (cell : Cell α) : Prop :=
  cell = Cell.initial log.initial ∨
  ∃ w i, i < t ∧ log.Issued w i ∧ w.Writes cell.value ∧ log.tag w = cell.tag

/-- A propagation can repeat any old report. We allow more copies than a
real reader sends, including copies from readers that never finish. -/
def Message (t : Nat) (cell : Cell α) : Prop :=
  (∃ w i, i < t ∧ log.Issued w i ∧ w.Writes cell.value ∧ log.tag w = cell.tag) ∨
  ∃ earlier peer, earlier ≤ t ∧ log.disk earlier peer = cell

/-- Local storage rules. One event may save the final image of a step or
leave the disk alone. Each incoming pair has a genuine source. -/
structure Durable [DecidableEq α] : Prop where
  boot : ∀ p, log.disk 0 p = Cell.initial log.initial
  reserve : ∀ i p, log.reserved i p ≤ log.reserved (i + 1) p
  step : ∀ t p, log.disk (t + 1) p = log.disk t p ∨
    ∃ cell, log.Message t cell ∧ (log.disk t p).install cell = some (log.disk (t + 1) p)

variable {log} [DecidableEq α] (run : log.Durable)
include run

theorem reserved_mono (p : Nat) {i j : Nat} (prior : i ≤ j) : log.reserved i p ≤ log.reserved j p := by
  induction prior with
  | refl => exact Nat.le_refl _
  | step _ ih => exact Nat.le_trans ih (run.reserve _ p)

theorem monotone (peer : Nat) {i j : Nat} (prior : i ≤ j) :
    (log.disk i peer).tag ≤ (log.disk j peer).tag := by
  induction prior with
  | refl => exact Tag.le_refl _
  | @step t _ ih =>
    rcases run.step t peer with unchanged | ⟨_, _, saved⟩
    · rwa [unchanged]
    · exact Tag.trans ih (Cell.installed saved).2.1

theorem provenance (t peer : Nat) : log.Origin t (log.disk t peer) := by
  induction t using Nat.strongRecOn generalizing peer with
  | ind t ih =>
    cases t with
    | zero => exact Or.inl (run.boot peer)
    | succ t =>
      -- Either this is an original write or we can step back to a disk
      -- that already held the pair. An unchanged disk is a local copy.
      have old : log.Message t (log.disk (t + 1) peer) := by
        have same : log.Message t (log.disk t peer) := Or.inr ⟨t, peer, Nat.le_refl _, rfl⟩
        rcases run.step t peer with unchanged | ⟨cell, source, saved⟩
        · rwa [unchanged]
        rcases (Cell.installed saved).1 with unchanged | copied
        · rwa [unchanged]
        · rwa [copied]

      rcases old with ⟨w, i, before, issue, written, tag⟩ | ⟨s, p, earlier, same⟩
      · exact Or.inr ⟨w, i, by omega, issue, written, tag⟩
      rw [← same]
      rcases ih s (by omega) p with initial | ⟨w, i, before, issue, written, tag⟩
      · exact Or.inl initial
      · exact Or.inr ⟨w, i, by omega, issue, written, tag⟩

theorem writer_order {a b : Call α} {i j : Nat} (first : log.Issued a i)
    (second : log.Issued b j) (same : (log.tag a).writer = (log.tag b).writer)
    (prior : i < j) : (log.tag a).counter < (log.tag b).counter := by
  have saved := reserved_mono run (log.tag a).writer (show i + 1 ≤ j from prior)
  rw [first.stored, same] at saved
  obtain ⟨_, _, fresh⟩ := second.fresh
  have next := congrArg Tag.counter fresh
  simp only [Tag.next] at next
  omega

theorem unique_write {a b : Call α} {i j : Nat} (first : log.Issued a i)
    (second : log.Issued b j) (same : log.tag a = log.tag b) : a = b := by
  rcases Nat.lt_trichotomy i j with earlier | rfl | later
  · have lt := writer_order run first second (congrArg Tag.writer same) earlier
    rw [same] at lt
    exact absurd lt (Nat.lt_irrefl _)
  · exact Option.some.inj (first.assigned.symm.trans second.assigned)
  · have lt := writer_order run second first (congrArg Tag.writer same.symm) later
    rw [same] at lt
    exact absurd lt (Nat.lt_irrefl _)

end Trace
end QuorumKit.ABD.History
