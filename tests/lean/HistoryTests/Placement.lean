import QuorumKit.Placement.History.Check
import QuorumKit.Placement.History.Selection

/-!
# Can two disks on A use the last two slots?

A owns stores 10 and 11. B owns 12. Try selecting three stores with
the host check removed. A power cut at A loses two copies at once.
-/

namespace HistoryTests.Placement
open QuorumKit.Placement

private def first : Store := ⟨10, ⟨1, 1, 1, false⟩, 8, 1⟩
private def second : Store := ⟨12, ⟨2, 2, 1, false⟩, 8, 1⟩
private def spare : Store := ⟨13, ⟨3, 1, 2, false⟩, 8, 2⟩
private def disks := [first, { first with id := 11 }, second]
private def policy : Policy := ⟨3, 2, 1, 8⟩

private def pick (request : Policy) (pool : List Store) : Reason ⊕ List Nat :=
  match select request pool (fun _ => 0) with
  | .ok stores => .inr (stores.map Store.id)
  | .error cause => .inl cause

-- Check two assignments from the same inventory. Moving the third copy
-- off the north office's second disk makes one power cut cost one copy.
example : policy.legal [first, second, { first with id := 11 }] = false := by decide
example : policy.legal [spare, { first with id := 11 }, second] = true := by decide

example : pick policy disks = .inl .hosts := by decide
example : pick policy (spare :: disks) = .inr [10, 12, 13] := by cbv
example : pick { policy with zones := 3 } (spare :: disks) = .inl .domains := by cbv
example : pick policy [first, second, { spare with free := 7 }] = .inl .space := by decide
example : pick policy [first, second, { spare with host.maintenance := true }] = .inl .space := by decide
example : pick policy (first :: disks) = .inl .inventory := by decide
example : pick { policy with copies := 0 } disks = .inl .policy := by decide

private def audit (request : Policy) (pool : List Store) (ids : List Nat) :
    Violation ⊕ List Nat :=
  match check request pool ids with
  | .ok stores => .inr (stores.map Store.id)
  | .error cause => .inl cause

-- The north office owns both top-ranked disks. The writer uses just
-- one of them, so losing that office leaves two copies for Bob.
private def preferred := select policy (spare :: disks) fun store =>
  if store.host.id = first.host.id then 10 else 1

example : preferred = .ok [first, second, spare] := by cbv

-- The allocator can pick the spare as writer and the second disk on A.
example : audit policy (spare :: disks) [13, 11, 12] = .inr [13, 11, 12] := by decide
example : audit policy disks [10, 12, 11] = .inl (.sharedHost 10 11 1) := by decide
example : audit policy disks [10, 10, 12] = .inl (.sharedHost 10 10 1) := by decide
example : audit policy disks [10, 12, 13] = .inl (.unknown 13) := by decide
example : audit policy (spare :: disks) [10, 12] = .inl .assignment := by decide
example : audit policy (first :: disks) [10, 12, 13] = .inl .inventory := by decide
example : audit policy ({ first with id := 14, host.rack := 3 } :: disks) [10, 12, 14] =
    .inl .inventory := by decide
example : audit { policy with bytes := 0 } (spare :: disks) [10, 12, 13] = .inl .policy := by decide

-- Keep the space, rack and zone checks. Count disks in place of hosts.
example : (disks.map Store.id).Nodup ∧ disks.length = policy.copies ∧
    disks.all (·.available policy.bytes) ∧
    (disks.map (·.host.rack)).eraseDups.length = policy.racks ∧
    (disks.map (·.host.zone)).eraseDups.length = policy.zones ∧
    (disks.filter (·.host.id != 1)).length = 1 := by decide

end HistoryTests.Placement
