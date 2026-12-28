import QuorumKit.Sharding.Routing
import QuorumKit.Sharding.History.Map
import QuorumKit.Specification.Ownership

/-!
# Can an old batch write through the split?

One item belongs to each child. A match on the first item alone would
let a disk report for the other child through. Check every accepted
item against the receiving gate. A saved stop blocks even a request
whose generation and term still match.
-/

namespace QuorumKit.Sharding.History

variable {size : Nat} {gate parent child : Gate size} {request : Request size} {items : List (Request size)}
  {current : RangeMap size} {next : Row size} {term : Nat}

theorem older {old fresh : Route} (prior : old.generation < fresh.generation) :
    refresh (some fresh) old = some fresh := by
  simp [refresh, prior, Nat.not_lt_of_le (Nat.le_of_lt prior)]

theorem admitted (accepted : (gate.apply request items).2 = .accepted) :
    ∀ item ∈ request :: items,
      gate.retired = false ∧ item.route = gate.route ∧ gate.row.arc.contains item.key := by
  unfold Gate.apply at accepted
  split at accepted <;> try contradiction
  rename_i allowed
  have all : (request :: items).all gate.allows := by simpa using allowed
  intro item member
  simpa [Gate.allows, and_assoc] using List.all_eq_true.mp all item member

theorem replay (accepted : (gate.apply request items).2 = .accepted) :
    ((gate.apply request items).1.apply request items).2 = .duplicate := by
  unfold Gate.apply at *
  split at accepted <;> try contradiction
  rename_i allowed
  split at accepted <;> try contradiction
  rename_i first
  simp only [allowed, first, ite_true, ite_false]
  split
  · simp
  · contradiction

/-- Retiring one range leaves every other range in the group alone. -/
theorem other_range (different : next.arc ≠ gate.row.arc) : gate.stop next term = gate := by
  have differentRow : next ≠ gate.row := fun same => different (congrArg Row.arc same)
  simp [Gate.stop, differentRow]

theorem stopped (retired : gate.retired) (request : Request size) (items : List (Request size)) :
    gate.apply request items = (gate, .retry) := by simp [Gate.apply, Gate.allows, retired]

theorem handoff (opened : parent.child current next term = some child) :
    parent.retired ∧ child.row ∈ current.rows ∧ parent.row.generation < child.row.generation ∧
    ∀ key, child.row.arc.contains key → parent.row.arc.contains key := by
  unfold Gate.child at opened
  split at opened <;> try contradiction
  rename_i checked
  cases opened
  exact ⟨checked.1, checked.2.1, checked.2.2.2, Arc.within_iff.mp checked.2.2.1⟩

/-- A call that reached a child came to the unique owner of that key.
The parent's old route fails even if its group keeps one child. -/
theorem child_accepts (opened : parent.child current next term = some child)
    (accepted : (child.apply request items).2 = .accepted) :
    current.lookup request.key = some child.row ∧ parent.row.generation < request.route.generation ∧
    parent.apply request items = (parent, .retry) := by
  obtain ⟨off, member, newer, _⟩ := handoff opened
  obtain ⟨_, route, inside⟩ := admitted accepted request List.mem_cons_self
  rw [route]
  exact ⟨Cache.lookup_iff.mpr ⟨member, inside⟩, newer, stopped off _ _⟩

theorem absence {terms : Nat → Nat} {reply : Request size}
    (accepted : confirmsAbsence current terms request reply) :
    reply = request ∧ ∃ row, current.maps request.key row ∧ request.route = row.route (terms row.group) := by
  simp only [confirmsAbsence, Bool.and_eq_true, beq_iff_eq] at accepted
  refine ⟨accepted.1.symm, ?_⟩
  obtain ⟨row, owns⟩ := current.covers request.key
  have sent := accepted.2
  simp [Cache.request, Cache.lookup_iff.mpr owns] at sent
  exact ⟨row, owns, (congrArg Request.route sent).symm⟩

/-- Count every open gate, including one that receives no requests. -/
def active (gates : List (Gate size)) (key : Fin size) (route : Route) : Prop :=
  ∃ gate ∈ gates, gate.retired = false ∧ gate.row.arc.contains key ∧ route = gate.route

def acceptedBy (gates : List (Gate size)) (key : Fin size) (route : Route) : Prop :=
  ∃ gate ∈ gates, ∃ request items, (gate.apply request items).2 = .accepted ∧
    request.key = key ∧ request.route = route

/-- The host opens a gate from a committed assignment and the group's
current term. A retired gate can still receive the old packets. -/
theorem ownership (gates : List (Gate size)) (terms : Nat → Nat)
    (registered : ∀ gate ∈ gates, gate.retired = false →
      gate.row ∈ current.rows ∧ gate.term = terms gate.row.group) :
    Specification.Ownership (active gates) (acceptedBy gates) := by
  constructor
  · rintro key first second ⟨left, listed, serving, inside, rfl⟩
      ⟨right, known, openGate, covered, rfl⟩
    obtain ⟨firstRow, firstTerm⟩ := registered left listed serving
    obtain ⟨secondRow, secondTerm⟩ := registered right known openGate

    have same := current.unique key left.row right.row ⟨firstRow, inside⟩ ⟨secondRow, covered⟩
    simp [Gate.route, firstTerm, secondTerm, same]
  · rintro key route ⟨gate, member, call, batch, saved, rfl, rfl⟩
    obtain ⟨serving, same, inside⟩ := admitted saved call List.mem_cons_self
    exact ⟨gate, member, serving, inside, same⟩

end QuorumKit.Sharding.History
