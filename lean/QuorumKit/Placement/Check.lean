import QuorumKit.Placement.Selection

/-!
# Could an allocator choose these disks?

Save the policy and the inventory when the allocator runs. A later
inventory can put a reused store ID on a different host. Check the
recorded IDs in order so the first one still names the writer.
-/

namespace QuorumKit.Placement

inductive Violation where
  | policy
  | inventory
  | unknown (id : Nat)
  | sharedHost (first second host : Nat)
  | assignment
  deriving DecidableEq, Repr

def resolve (pool : List Store) : List Nat → Except Violation (List Store)
  | [] => .ok []
  | id :: rest =>
    match pool.find? (·.id == id) with
    | none => .error (.unknown id)
    | some store => (resolve pool rest).map (store :: ·)

private def explain : List Store → Violation
  | [] => .assignment
  | first :: rest =>
    match rest.find? (·.host.id == first.host.id) with
    | some second => .sharedHost first.id second.id first.host.id
    | none => explain rest

def check (policy : Policy) (pool : List Store) (ids : List Nat) : Except Violation (List Store) :=
  if !policy.valid then .error .policy
  else if !consistent pool then .error .inventory
  else
    match resolve pool ids with
    | .error reason => .error reason
    | .ok stores =>
      -- Scores rank legal answers. They play no part in checking a recording.
      if policy.legal stores then .ok stores else .error (explain stores)

end QuorumKit.Placement
