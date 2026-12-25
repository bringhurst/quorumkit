import QuorumKit.Foundation.Overlap

/-!
# Who signed both receipts?

Find B on both receipts. Add D to each receipt and look again. Now we
have a second name to check if B says two different things.
-/

namespace HistoryTests.Overlap
open QuorumKit.Foundation

private def first (p : String) := ["A", "B"].contains p
private def second (p : String) := ["B", "C"].contains p
private def faulty (p : String) := p == "B"

example : ¬ ∃ p ∈ ["A", "B", "C"], first p ∧ second p ∧ faulty p = false := by
  simp [first, second, faulty]

private def members := ["A", "B", "C", "D"]
private def steve (p : String) := first p || p == "D"
private def shirley (p : String) := second p || p == "D"

example : ∃ p ∈ members, steve p ∧ shirley p ∧ faulty p = false := by
  exact (honest_overlap members steve shirley faulty 1 (by decide) (by decide)
    (by decide) (by decide)).2

-- With two faulty identities and seven voters, two sets of five still work.
example (signed : String → Nat → Bool) (faults : Nat → Bool)
    (few : (List.range 7).countP faults ≤ 2)
    (saved : ∀ p ∈ List.range 7, faults p = false → ∀ x y, signed x p → signed y p → x = y)
    (one : 5 ≤ (List.range 7).countP (signed "Steve"))
    (two : 5 ≤ (List.range 7).countP (signed "Shirley")) : False := by
  have impossible := same_round (List.range 7) signed faults 2 (by decide) few saved
    "Steve" "Shirley" one two
  contradiction

end HistoryTests.Overlap
