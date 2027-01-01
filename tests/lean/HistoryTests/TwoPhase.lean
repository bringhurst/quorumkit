import QuorumKit.AtomicCommit.History.Checkpoint

/-!
# What does east know when the coordinator stops?

East has prepared for transaction 41. Let west vote yes in one run
and no in the other. Stop the coordinator just after telling west.
Both runs leave east with the same disk.
-/

namespace HistoryTests.TwoPhase
open QuorumKit.AtomicCommit

private def transaction : Transaction := ⟨41, [7, 8]⟩
private def other : Transaction := ⟨41, [7, 9]⟩
private def west : Reply := ⟨transaction, 7, .prepared⟩
private def east : Reply := ⟨transaction, 8, .prepared⟩
private def no : Reply := ⟨transaction, 7, .rejected⟩
private def empty : Participant := {}
private def waiting := empty.prepare transaction transaction 8 .prepared

example : empty.prepare transaction other 7 .prepared = empty := by decide
example : empty.prepare transaction transaction 9 .prepared = empty := by decide
example : waiting.prepare transaction transaction 8 .rejected = waiting := by decide
example : waiting.tell transaction other 8 .commit = waiting := by decide
example : empty.tell transaction transaction 8 .commit = empty := by decide
example : transaction.pick [east, east] = none := by decide
example : transaction.pick [east, { west with transaction := other }] = none := by decide
example : transaction.pick [east, west] = some .commit := by decide
example : transaction.pick [east, no] = some .abort := by decide
example : transaction.decide (transaction.pick [east, west]) [no] = some .commit := by decide
example : transaction.decide (transaction.pick [east, no]) [west, east] = some .abort := by decide

-- The local choice has the same input in both runs. Either answer fails.
example (timeout : Participant → Outcome) :
    some (timeout waiting) ≠ transaction.pick [east, west] ∨
      some (timeout waiting) ≠ transaction.pick [east, no] := by
  cases timeout waiting <;> decide

-- Tell only west. Crash, reopen the slot and tell east.
private def ready : History.Journal :=
  let journal : History.Journal := {}
  (journal.update 7 (empty.prepare transaction transaction 7 .prepared)).update 8 waiting

private def saved := { ready with decision := transaction.decide ready.decision [west, east] }
private def cut := saved.update 7 ((saved.part 7).tell transaction transaction 7 .commit)
private def done := cut.update 8 ((cut.part 8).tell transaction transaction 8 .commit)

private def held := (cut.part 8).checkpoint transaction 8
private def released := (done.part 8).checkpoint transaction 8

example : held.reopen transaction 8 = some waiting ∧ waiting.reserved := by decide
example : held.reopen other 8 = none := by decide
example : held.reopen { transaction with id := 42 } 8 = none := by decide
example : held.reopen { transaction with groups := [8, 7] } 8 = none := by decide
example : held.reopen transaction 7 = none := by decide
example : ({ released with vote := none }).reopen transaction 8 = none := by decide
example : ({ released with vote := some .rejected }).reopen transaction 8 = none := by decide
example : (Proposal.mk transaction .commit).reopenDecision other = none := by decide

-- A duplicate notice after reopen cannot change the saved result.
example : ((released.reopen transaction 8).map fun disk =>
    (disk.reserved, (disk.tell transaction transaction 8 .abort).learned)) =
      some (false, some .commit) := by decide

-- A participant can learn abort before it has been asked to vote.
example : ((empty.tell transaction transaction 8 .abort).checkpoint transaction 8).reopen transaction 8 =
    some { learned := some .abort } := by decide

example : cut.learned 7 = some .commit ∧ cut.learned 8 = none := by decide
example : done.learned 7 = some .commit ∧ done.learned 8 = some .commit := by decide

example : History.Safe transaction done := by
  have votes : History.Run transaction {} ready :=
    .save (.save .now (.prepare 7 transaction .prepared)) (.prepare 8 transaction .prepared)
  have chosen : History.Run transaction {} saved := by
    refine .save votes (.decide [west, east] ?_)
    intro group vote sent
    simp [west, east] at sent
    rcases sent with ⟨rfl, rfl⟩ | ⟨rfl, rfl⟩ <;> decide

  have interrupted : History.Run transaction {} cut := .save chosen (.tell 7 .commit (by decide))
  have reopened : History.Run transaction {} done :=
    .save (.save interrupted .restart) (.tell 8 .commit (by decide))
  exact (reopened.preserve (History.start transaction)).1

end HistoryTests.TwoPhase
