/-!
# Who owns zero?

On a ring of 16 keys, west owns [12,4). Split at zero. West keeps
12 through 15. East gets 0 through 3. Try splitting [15,0) the
same way. It has room for just one key.

See Karger et al., Consistent Hashing and Random Trees, §3. Here a
token starts its interval. The caller maps application keys to tokens.
-/

namespace QuorumKit.Sharding

/-- Equal ends give a full turn. Use `none` for an empty selection. -/
structure Arc (size : Nat) where
  start : Fin size
  stop : Fin size
  deriving DecidableEq, Repr

namespace Arc
variable {size : Nat}

def contains (arc : Arc size) (key : Fin size) : Bool :=
  if arc.start < arc.stop then decide (arc.start ≤ key ∧ key < arc.stop)
  else decide (arc.start ≤ key ∨ key < arc.stop)

def overlaps (arc other : Arc size) : Bool :=
  arc.contains other.start || other.contains arc.start

/-- A proper arc leaves a gap. Check the whole candidate against it. -/
def within (arc other : Arc size) : Bool :=
  decide (other.start = other.stop) || !arc.overlaps ⟨other.stop, other.start⟩

def adjacent (arc other : Arc size) : Bool :=
  decide (arc.stop = other.start) && !arc.overlaps other

def join (arc other : Arc size) : Option (Arc size) :=
  if arc.adjacent other then some ⟨arc.start, other.stop⟩ else none

def split (arc : Arc size) (cut : Fin size) : Option (Arc size × Arc size) :=
  if arc.contains cut && cut != arc.start then some (⟨arc.start, cut⟩, ⟨cut, arc.stop⟩)
  else none

def width (arc : Arc size) : Nat :=
  if arc.start < arc.stop then arc.stop.val - arc.start.val
  else size - arc.start.val + arc.stop.val

def halve (arc : Arc size) : Option (Arc size × Arc size) :=
  if arc.width % 2 = 0 then
    let mid := (arc.start.val + arc.width / 2) % size
    arc.split ⟨mid, Nat.mod_lt _ (Nat.zero_lt_of_lt arc.start.isLt)⟩
  else none

end Arc
end QuorumKit.Sharding
