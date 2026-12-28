import QuorumKit.Sharding.Map

/-!
# How many orders move when a fifth group joins?

Start with 80 tokens. Give each of four groups 20, then give each of
five groups 16. Compare that move with choosing the highest score for
one key and group. Can an old group take a key from another old group?

See Thaler and Ravishankar, Using Name-Based Mappings to Increase Hit
Rates, §II. The caller chooses the key function and the score. Every
cashier must use the same pair. No step needs a clock or host address.
-/

namespace QuorumKit.Sharding

/-- Give each ring position an equal range, starting at zero. A group
can hold several positions. See DeCandia et al., Dynamo, §4.2. -/
def RangeMap.equal (size : Nat) (owners : List Nat) (generation : Nat) : Option (RangeMap size) := do
  if positive : 0 < size then
    guard (owners ≠ [] ∧ size % owners.length = 0)

    let width := size / owners.length
    let token := fun index => Fin.mk (index * width % size) (Nat.mod_lt _ positive)
    let rows := owners.zipIdx.map fun (group, index) =>
      Row.mk ⟨token index, token (index + 1)⟩ group generation

    RangeMap.check rows
  else none

def modulo (key : Nat) (groups : List Nat) : Option Nat :=
  groups[key % groups.length]?

/-- Give a tie to the smaller group ID. -/
def prefers (score : Nat → Nat) (first second : Nat) : Prop :=
  score second < score first ∨ (score second = score first ∧ first ≤ second)

instance (score : Nat → Nat) (first second : Nat) : Decidable (prefers score first second) := by
  unfold prefers
  infer_instance

def rendezvous (score : Nat → Nat) : List Nat → Option Nat
  | [] => none
  | group :: rest =>
    match rendezvous score rest with
    | none => some group
    | some best => some (if prefers score group best then group else best)

end QuorumKit.Sharding
