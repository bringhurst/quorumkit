import QuorumKit.Sharding.History.Routing
import QuorumKit.Sharding.Transfer

/-!
# Which writer can run while the coordinator is down?

Before the freeze the sources own their rows. After publication the
targets have rows and no permission to serve. Activation lifts the
pause. Check the whole gate list at each cut, including idle writers.
-/

namespace QuorumKit.Sharding.History

variable {size : Nat} {book next : Directory size} {edit : Edit size} {task : Task size}
  {command : Command} {revision version : Nat} {image : List UInt8} {row : Row size}

/-- Even disjoint reservations must start with a fresh view. Every
participant shared with a pending job prevents the reservation. -/
theorem reserved (saved : book.reserve edit = some next) :
    edit.version = book.version ∧ edit.current book.table ∧
    ∀ pending ∈ book.tasks, pending.edit.operation ≠ edit.operation ∧
      (pending.holds → ∀ group ∈ edit.participants book.table, group ∉ pending.groups) := by
  simp [Directory.reserve, guard] at saved
  split at saved <;> try contradiction
  split at saved <;> try contradiction
  rename_i current available
  refine ⟨current.1, current.2, ?_⟩
  intro pending member
  obtain ⟨different, free⟩ := available pending member
  exact ⟨different, fun held => free.resolve_left (by simp [held])⟩

theorem forward_only (frozen : task.stage ≠ .intent) :
    task.advance revision .abort = none := by
  cases state : task.stage <;> simp_all [Task.advance]

theorem verified (saved : task.advance revision command = some (.verified image)) :
    task.stage = .sealed image ∧ command = .verify image := by
  cases state : task.stage <;> cases command <;> simp [Task.advance, state] at saved
  all_goals first | exact ⟨congrArg Stage.sealed saved.2,
    congrArg Command.verify (saved.1.symm.trans saved.2)⟩ | simp_all

/-- A delayed decision from another operation cannot publish this map. -/
theorem published (saved : task.advance revision command = some (.published version)) :
    version = revision ∧ (∃ image, task.stage = .verified image) ∧
    command = .publish ⟨task.edit.operation, task.groups, true⟩ := by
  cases state : task.stage <;> cases command <;> simp [Task.advance, state] at saved
  all_goals simp_all

theorem activated (saved : task.advance revision command = some (.serving version)) :
    task.stage = .published version ∧ command = .activate := by
  cases state : task.stage <;> cases command <;> simp [Task.advance, state] at saved
  all_goals simp_all

/-- A paused row can receive the old request. Its local check fails even
if the sender still has the right generation and term. -/
theorem paused (terms : Nat → Nat) (listed : task ∈ book.tasks) (member : row ∈ book.table.rows)
    (waiting : task.pauses row) :
    ∃ gate ∈ book.gates terms, gate.row = row ∧ ∀ call items, gate.apply call items = (gate, .retry) := by
  refine ⟨_, List.mem_map_of_mem member, rfl, stopped ?_⟩
  exact List.any_eq_true.mpr ⟨task, listed, waiting⟩

/-- The range map type carries the full-turn and disjointness proofs.
Every directory state, including each intermediate save, uses that map. -/
theorem transfer (book : Directory size) (terms : Nat → Nat) :
    Specification.Covers book.table.maps ∧
    Specification.Ownership (active (book.gates terms)) (acceptedBy (book.gates terms)) := by
  refine ⟨book.table.covers, ownership (current := book.table) _ terms ?_⟩
  intro gate member _
  obtain ⟨row, present, rfl⟩ := List.mem_map.mp member
  exact ⟨present, rfl⟩

end QuorumKit.Sharding.History
