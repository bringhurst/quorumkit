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
  writer : Nat
  calls : List (Call α)
  tag : Call α → Tag
  disk : Nat → Nat → Cell α
  reserved : Nat → Nat
  owner : Nat → Option (Call α)

namespace Trace
variable {α : Type} (log : Trace α)

/-- The writer saves its new counter before any copy of this pair can escape.
The event identifies the call even if the response is lost. -/
structure Issued (w : Call α) (t : Nat) : Prop where
  member : w ∈ log.calls
  started : w.start ≤ t
  assigned : log.owner t = some w
  writes : ∃ value, w.Writes value
  fresh : log.tag w = Tag.next Tag.initial (log.reserved t) log.writer
  stored : log.reserved (t + 1) = (log.tag w).counter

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
  reserve : ∀ i, log.reserved i ≤ log.reserved (i + 1)
  step : ∀ t p, log.disk (t + 1) p = log.disk t p ∨
    ∃ cell, log.Message t cell ∧ (log.disk t p).install cell = some (log.disk (t + 1) p)

variable {log} [DecidableEq α] (run : log.Durable)
include run

theorem reserved_mono {i j : Nat} (prior : i ≤ j) : log.reserved i ≤ log.reserved j := by
  induction prior with
  | refl => exact Nat.le_refl _
  | step _ ih => exact Nat.le_trans ih (run.reserve _)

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
    (second : log.Issued b j) (prior : i < j) : (log.tag a).counter < (log.tag b).counter := by
  have saved := reserved_mono run (show i + 1 ≤ j from prior)
  rw [first.stored] at saved
  rw [second.fresh]
  simp only [Tag.next]
  omega

theorem unique_write {a b : Call α} {i j : Nat} (first : log.Issued a i)
    (second : log.Issued b j) (same : log.tag a = log.tag b) : a = b := by
  rcases Nat.lt_trichotomy i j with earlier | rfl | later
  · exact absurd (writer_order run first second earlier) (by rw [same]; exact Nat.lt_irrefl _)
  · exact Option.some.inj (first.assigned.symm.trans second.assigned)
  · exact absurd (writer_order run second first later) (by rw [same]; exact Nat.lt_irrefl _)

end Trace
end QuorumKit.ABD.History
