/-!
# Can the archive lose one machine after a repair?

Count complete copies of the same sealed image. A second disk on the
same machine will go offline with the first. The caller names each
copy, the host it lives on and the bytes that disk can still read.
-/

namespace QuorumKit.Specification

structure Replicas {Copy Image : Type} (required : Nat) (copies : List Copy)
    (id host : Copy → Nat) (readable : Copy → Image → Prop) (image : Image) : Prop where
  count : required ≤ copies.length
  disks : (copies.map id).Nodup
  hosts : (copies.map host).Nodup
  intact : ∀ copy ∈ copies, readable copy image

end QuorumKit.Specification
