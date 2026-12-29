import QuorumKit.Sharding.Arc

/-!
# Where does the spare key go?

Split 16 keys three ways. Give the extra key to the first range. Its
neighbors start at 6 and 11. Keep the last cut at 16 until we turn it
into a ring endpoint. A 64-bit ring needs 65 bits for that cut.
-/

namespace QuorumKit.Sharding

structure Partition (size : Nat) where
  count : Nat
  positive : 0 < count
  fits : count ≤ size

namespace Partition
variable {size : Nat}

/-- Of the first i rows, at most the remainder get one extra key each. -/
def cut (p : Partition size) (i : Nat) : Nat :=
  i * (size / p.count) + min i (size % p.count)

def token (p : Partition size) (i : Nat) : Fin size :=
  ⟨p.cut i % size, Nat.mod_lt _ (Nat.lt_of_lt_of_le p.positive p.fits)⟩

def arc (p : Partition size) (i : Fin p.count) : Arc size :=
  ⟨p.token i.val, p.token (i.val + 1)⟩

end Partition
end QuorumKit.Sharding
