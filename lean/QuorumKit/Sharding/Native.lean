import QuorumKit.Sharding.Partition

/-!
# Can an unsigned key cross zero?

Run point and range tests on machine words. Convert the partition count
to a natural number before computing a cut. A full turn needs one more
bit than a token. Keep that bit separate on the way in and out of C.
-/

namespace QuorumKit.Sharding.Native

@[export quorumkit_lean_ring_contains]
def contains (start stop key : UInt64) : Bool :=
  let parity := Bool.xor (decide (start < stop)) (decide (key < start))
  !(Bool.xor parity (decide (key < stop)))

/-- Compare the request with the receiving group's saved assignment and term.
A committed stop closes this range even to a packet with a matching route. -/
@[export quorumkit_lean_ring_allows]
def allows (start stop group generation term : UInt64) (retired : Bool)
    (key target epoch leaderTerm : UInt64) : Bool :=
  !retired && target == group && epoch == generation && leaderTerm == term && contains start stop key

/-- Moving a range preserves its endpoints. Check the old assignment again
so a delayed change cannot replace a newer owner. -/
@[export quorumkit_lean_ring_reassign]
def canReassign (start stop group generation : UInt64)
    (first last owner epoch nextEpoch : UInt64) : Bool :=
  start == first && stop == last && group == owner && generation == epoch && decide (generation < nextEpoch)

@[export quorumkit_lean_ring_overlaps]
def overlaps (a b c d : UInt64) : Bool :=
  contains a b c || contains c d a

@[export quorumkit_lean_ring_within]
def within (a b c d : UInt64) : Bool :=
  -- Only a proper outer range has a gap to test.
  c == d || !overlaps a b d c

@[export quorumkit_lean_ring_split]
def canSplit (start stop cut : UInt64) : Bool :=
  contains start stop cut && cut != start

@[export quorumkit_lean_ring_join]
def canJoin (a b c d : UInt64) : Bool :=
  b == c && !overlaps a b c d

@[export quorumkit_lean_ring_width]
def width (start stop : UInt64) : UInt64 := stop - start

/-- A directory edit can only halve a row or reverse that split. Compare
both outside ends and the shared cut before comparing the two widths. -/
@[export quorumkit_lean_ring_halves]
def halves (start stop a b c d : UInt64) : Bool :=
  start == a && b == c && stop == d && canSplit start stop c && width a b == width c d

/-- The caller checks the index and the high bit. Compute the next cut
before converting it back to a word, even at index `UINT64_MAX`. -/
@[export quorumkit_lean_ring_cut]
def cut (low : UInt64) (full : Bool) (index : UInt64) (next : Bool) : UInt64 :=
  let count := if full then 2^64 else low.toNat
  if h : 0 < count ∧ count ≤ 2^64 then
    let p : Partition (2^64) := ⟨count, h.1, h.2⟩
    (p.token (index.toNat + next.toNat)).val.toUInt64
  else 0

end QuorumKit.Sharding.Native
