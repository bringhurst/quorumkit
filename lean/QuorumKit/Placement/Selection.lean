/-!
# Do three free disks give us three copies?

A has two disks. B has one. C is down for maintenance. Pull A's plug
and two disks go away together. Wait for another host. Check racks and
zones too when the policy asks for them.

See Weil et al., CRUSH, §3.2 on placement rules. This small model tries
each combination in rank order. The first store is the data writer.
The metadata group elects its own leader.
-/

namespace QuorumKit.Placement

structure Host where
  id : Nat
  rack : Nat
  zone : Nat
  maintenance : Bool := false
  deriving DecidableEq, Repr

structure Store where
  id : Nat
  host : Host
  free : Nat
  weight : Nat := 1
  deriving DecidableEq, Repr

structure Policy where
  copies : Nat
  racks : Nat
  zones : Nat
  bytes : Nat
  deriving DecidableEq, Repr

inductive Reason where
  | policy
  | inventory
  | space
  | hosts
  | domains
  deriving DecidableEq, Repr

/-- Store IDs are unique. Two stores on A must describe the same A. -/
def consistent (stores : List Store) : Bool :=
  decide (stores.map Store.id).Nodup && stores.all fun first =>
    stores.all fun second => first.host.id != second.host.id || first.host == second.host

def Store.available (store : Store) (bytes : Nat) : Bool :=
  !store.host.maintenance && bytes ≤ store.free && 0 < store.weight

def Policy.valid (policy : Policy) : Bool :=
  decide (0 < policy.copies ∧ 0 < policy.bytes ∧ policy.racks ≤ policy.copies ∧
    policy.zones ≤ policy.copies)

/-- Rack names are local to a zone. -/
def Policy.legal (policy : Policy) (chosen : List Store) : Bool :=
  chosen.length == policy.copies && chosen.all (·.available policy.bytes) &&
    decide (chosen.map (·.host.id)).Nodup &&
    policy.racks ≤ (chosen.map fun store => (store.host.zone, store.host.rack)).eraseDups.length &&
    policy.zones ≤ (chosen.map (·.host.zone)).eraseDups.length

/-- One draw per disk gives a seeded random order. Weighted rendezvous
uses the best of `weight` draws for each disk. Use the same draw for a
(group, store, ticket) across changes to the list of candidates. -/
def rank (draw : Nat → Nat → Nat) (weighted : Bool) (store : Store) : Nat :=
  let tickets := if weighted then store.weight else 1
  (List.range tickets).foldl (fun best ticket => max best (draw store.id ticket)) 0

/-- Search in order, taking the first store before trying to skip it. -/
def choices : Nat → List Store → List (List Store)
  | 0, _ => [[]]
  | _ + 1, [] => []
  | remaining + 1, store :: rest =>
    (choices remaining rest).map (store :: ·) ++ choices (remaining + 1) rest

def select (policy : Policy) (stores : List Store) (score : Store → Nat) :
    Except Reason (List Store) :=
  if !policy.valid then .error .policy
  else if !consistent stores then .error .inventory
  else
    let pool := stores.filter (·.available policy.bytes)
    if pool.length < policy.copies then .error .space
    else if (pool.map (·.host.id)).eraseDups.length < policy.copies then .error .hosts
    else
      let ordered := pool.mergeSort fun first second =>
        score first > score second || (score first == score second && first.id ≤ second.id)
      match (choices policy.copies ordered).find? policy.legal with
      | some assignment => .ok assignment
      | none => .error .domains

end QuorumKit.Placement
