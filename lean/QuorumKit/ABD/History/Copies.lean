import QuorumKit.ABD.Copies
import QuorumKit.ABD.History.Linearizability

/-!
# Which disk did the second trip need to change?

A read can finish on its first trip if the query already shows enough
copies. Recover the time and peer for each copy from the report itself.
These are the two witnesses for a read in `Trace.Execution`. A later
query still has to meet one of these disks, even after a restart.
-/

namespace QuorumKit.ABD.History.Trace
open Specification.AtomicRegister

variable {α : Type} [DecidableEq α] {log : Trace α} {op : Call α} {finish : Nat}
  {id : Request} {answers : List (Report α)} {value : α}

/-- The short read meets the same query and durability obligations as a
read that sent copies. Each report comes from a disk during this call. -/
theorem read_with_copies
    (reports : ∀ r ∈ answers, ∃ t, op.start ≤ t ∧ t ≤ finish ∧ log.disk t r.peer = r.cell)
    (done : Client.queryWithCopies log.group answers (.querying id) =
      .finished ⟨log.tag op, value⟩) :
    log.Queried op finish id ⟨log.tag op, value⟩ ∧ log.Saved op finish := by
  simp only [Client.queryWithCopies] at done
  split at done
  · rename_i best chosen
    simp only [Client.propagated] at done
    split at done
    · rename_i enough
      have same := Client.finished.inj done
      refine ⟨⟨answers, best, chosen, same, reports⟩, id, Client.copies best.cell answers, ?_, ?_⟩
      · rw [same] at enough ⊢
        exact enough
      · intro ack counted
        obtain ⟨r, member, rfl⟩ := List.mem_map.mp counted
        obtain ⟨t, after, before, disk⟩ := reports r (List.mem_filter.mp member).1
        exact ⟨t, after, before, congrArg Cell.tag disk⟩
    · contradiction
  · contradiction

end QuorumKit.ABD.History.Trace
