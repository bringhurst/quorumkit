import QuorumKit.Raft.History.Snapshot.Capture

/-!
# The fee book waits for one more entry

The snapshot covers position 2. The voter applies a four-byte fee and
an opening no-op. Count 28 and 24 bytes. The age alarm belongs to the
fee even if the next tick arrives long after the no-op.
-/

namespace QuorumKit.Raft.Capture.Examples

private def book : Sample := ⟨2, 4, some 52, .since 30, 39⟩
private def limits : Policy := ⟨some 2, some 52, some 10, 3⟩

example : choose {} book .routine = .wait none false := by decide
example : choose {} book .manual = .capture .manual := by decide
example : choose { entries := some 2 } book .routine = .capture .entries := by decide
example : choose { bytes := some 52 } book .routine = .capture .bytes := by decide
example : choose { bytes := some 53 } book .routine = .wait none false := by decide
example : choose { ageMs := some 10 } book .routine = .wait (some 40) false := by decide

-- Both size thresholds have fired. The gap holds the cut until the deadline.
example : choose limits book .routine = .wait (some 40) false := by decide
example : choose limits { book with now := 40 } .routine = .capture .age := by decide
example : choose limits { book with now := 51 } .routine = .capture .age := by decide
example : choose limits book .pressure = .capture .pressure := by decide
example : choose limits { book with change := .recovered } .routine = .capture .recovered := by decide
example : choose limits { book with change := .quiet, now := 60 } .routine = .wait none false := by decide
example : choose { limits with gap := 2 } book .routine = .capture .entries := by decide

-- A count still works on a store without an encoded length.
example : choose limits { book with bytes := none } .routine = .wait (some 40) true := by decide
example : choose { limits with gap := 2 } { book with bytes := none } .routine = .capture .entries := by decide

private def saved : Sample := ⟨4, 4, some 0, .quiet, 40⟩
example : choose limits saved .routine = .unchanged := by decide
example : choose limits saved .pressure = .unchanged := by decide
example : choose limits saved .manual = .unchanged := by decide

-- Reject each bad input before scheduling a write or arming a timer.
example : choose { entries := some 0 } book .manual = .invalid := by decide
example : choose { bytes := some 0 } book .routine = .invalid := by decide
example : choose { ageMs := some 0 } book .routine = .invalid := by decide
example : choose { gap := 0 } book .pressure = .invalid := by decide
example : choose limits { book with now := 29 } .manual = .invalid := by decide
example : choose limits { book with base := 5 } .pressure = .invalid := by decide
example : choose limits { book with applied := lastCut + 1 } .pressure = .invalid := by decide
example : choose limits { book with applied := lastCut } .routine = .capture .entries := by decide

private def late : Sample := { book with change := .since (lastTick - 10), now := lastTick - 1 }
example : choose limits late .routine = .wait (some lastTick) false := by decide
example : choose limits { late with now := lastTick } .routine = .capture .age := by decide
example : choose { limits with ageMs := some 11 } late .routine = .clockLimit := by decide

end QuorumKit.Raft.Capture.Examples
