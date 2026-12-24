import QuorumKit.Foundation.Majority

/-!
# Count the names on a ballot

Try a vote with names first. The replica uses the same rule with peer IDs.
-/

open QuorumKit

example : Foundation.hasMajority ["A", "B", "C"] (["A", "B"].contains ·) = true := by decide
example : Foundation.hasMajority ["A", "B", "C", "D"] (["A", "B"].contains ·) = false := by decide

-- A caller can unfold the voting rule and finish the proof with arithmetic.
example (voters : List UInt64) (votes : UInt64 → Bool) (won : Foundation.hasMajority voters votes = true) :
    voters.length < 2 * voters.countP votes := by
  simpa only [Foundation.hasMajority, decide_eq_true_eq] using won
