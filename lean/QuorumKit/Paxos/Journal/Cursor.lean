import Init

/-!
# How many bytes can B read after a crash?

B published 102 bytes at sequence eight. It wrote another 157 bytes
and lost power before publishing nine. Start the next write at byte
102. Use a fresh file if the whole next batch will not fit.

The host checks each record and syncs the data before publishing this
cursor. See Lamport, *Paxos Made Simple*, §2.5.
-/

namespace QuorumKit.Paxos.Journal

/-- The base contains all changes through `base`. Each new batch adds
one to `sequence`. Only the first `bytes` of the segment are published. -/
structure Cursor where
  base : Nat
  sequence : Nat
  bytes : Nat
  deriving DecidableEq, Repr

namespace Cursor

-- The shortest promise has a one-byte group name. The largest takeover
-- includes both voting tables and a 1 KiB command in every slot.
def minBatch := 96
def maxBatch := 67962456
def maxBatches := 65536
def maxBytes := 128 * 1024 * 1024

def valid (p : Cursor) : Bool :=
  let count := p.sequence - p.base
  decide (0 < p.base ∧ p.base ≤ p.sequence ∧ p.sequence < 2^64 ∧ count ≤ maxBatches ∧
    minBatch * count ≤ p.bytes ∧ p.bytes ≤ maxBatch * count ∧ p.bytes ≤ maxBytes)

/-- Zero requests a new base for a checkpoint. A full segment also
needs a new base. Include the pending changes in that base. -/
def plan (p : Cursor) (size : Nat) : Option Cursor :=
  if !p.valid || p.sequence + 1 ≥ 2^64 then none
  else if size ≠ 0 ∧ (size < minBatch ∨ size > maxBatch) then none
  else if size = 0 ∨ p.sequence - p.base = maxBatches ∨ p.bytes + size > maxBytes then
    some ⟨p.sequence + 1, p.sequence + 1, 0⟩
  else some ⟨p.base, p.sequence + 1, p.bytes + size⟩

end Cursor
end QuorumKit.Paxos.Journal
