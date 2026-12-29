import QuorumKit.Sharding.Arc

/-!
# Where did Alice's seventh charge go?

Range 7 stops after seven charges. Give both children a link to that
closed history. Each child starts a new log at zero. After a merge,
use the key to choose which child to read. A charge in one child has
no position in the other child's log.
-/

namespace QuorumKit.Sharding

/-- An end names an immutable log and its final record count. The data
service keeps the records and the results of requests in that log. -/
abbrev LogEnd := Nat × Nat

inductive Past (size : Nat) where
  | root
  | closed (prior : Past size) (tip : LogEnd)
  | fork (leftKeys : Arc size) (left right : Past size)
  deriving DecidableEq, Repr

variable {size : Nat}

def Past.path (key : Fin size) : Past size → List LogEnd
  | .root => []
  | .closed prior tip => prior.path key ++ [tip]
  | .fork leftKeys left right => if leftKeys.contains key then left.path key else right.path key

def Past.unused (name : Nat) : Past size → Bool
  | .root => true
  | .closed prior tip => name != tip.1 && prior.unused name
  | .fork _ left right => left.unused name && right.unused name

/-- Each split gets a fresh operation ID. Both siblings save it with
an identical parent image. Only the active log can change length. -/
structure Range (size : Nat) where
  keys : Arc size
  tip : LogEnd
  past : Past size := .root
  birth : Option Nat := none
  deriving DecidableEq, Repr

namespace Range

def finish (source : Range size) := Past.closed source.past source.tip

def divide (source : Range size) (operation west east : Nat) : Option (Range size × Range size) := do
  let (left, right) ← source.keys.halve
  guard (west != east && source.finish.unused west && source.finish.unused east)

  let child := fun keys name => Range.mk keys (name, 0) source.finish (some operation)
  return (child left west, child right east)

/-- Check both sibling records before publishing one new range. -/
def merge (west east : Range size) (name : Nat) : Option (Range size) := do
  let keys ← west.keys.join east.keys
  guard (west.birth.isSome && west.birth == east.birth && west.past == east.past)
  guard (keys.halve == some (west.keys, east.keys) && west.tip.1 != east.tip.1)

  let past := Past.fork west.keys west.finish east.finish
  guard (past.unused name)
  return { keys, tip := (name, 0), past }

end Range
end QuorumKit.Sharding
