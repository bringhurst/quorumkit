import QuorumKit.Placement.Selection

/-!
# Who gets the last spare?

Two groups want D. Reserve its last slot in the capacity service before
starting a learner. Cut power after D becomes the fourth voter. On restart
read both the reservation and the committed group before removing C.

See Raft §6 on joint consensus. This model orders one change at a time.
Each membership entry advances the configuration index once. The host
checks the expected view in the same log step that starts the change.
-/

namespace QuorumKit.Placement

/-- A store ID names a voter in this model. One outage can remove many
voters. List every combination the operator requires the move to survive. -/
structure Outage where
  voters : List Nat := []
  hosts : List Nat := []
  zones : List Nat := []
  deriving DecidableEq, Repr

def Outage.up (loss : Outage) (store : Store) : Bool :=
  !store.host.maintenance && !loss.voters.contains store.id && !loss.hosts.contains store.host.id &&
    !loss.zones.contains store.host.zone

def Outage.quorum (loss : Outage) (voters : List Store) : Bool :=
  decide (voters.length < 2 * voters.countP loss.up)

structure View where
  group : Nat
  term : Nat
  index : Nat
  voters : List Store
  joining : Option (List Store) := none
  operation : Option Nat := none
  deriving DecidableEq, Repr

def View.survives (view : View) (loss : Outage) : Bool :=
  loss.quorum view.voters && view.joining.all loss.quorum

structure Plan where
  operation : Nat
  original : View
  remove : Nat
  spare : Store
  policy : Policy
  budget : List Outage
  deriving DecidableEq, Repr

namespace Plan

def expanded (plan : Plan) := plan.original.voters ++ [plan.spare]

def replacement (plan : Plan) := plan.expanded.filter (·.id != plan.remove)

/-- The two joint lists and their final entries have separate log positions. -/
def changes (plan : Plan) : List View :=
  let start := plan.original
  let next := { start with index := start.index + 1, operation := some plan.operation }
  let four := { next with index := start.index + 2, voters := plan.expanded }

  [{ next with joining := some plan.expanded }, four,
    { four with index := start.index + 3, joining := some plan.replacement },
    { four with index := start.index + 4, voters := plan.replacement }]

/-- The policy checks the final placement. Every temporary list must
also survive each outage. The fourth voter needs its own host. -/
def approved (plan : Plan) : Bool :=
  plan.original.joining.isNone && plan.original.voters.length == plan.policy.copies &&
    plan.policy.bytes > 0 && consistent plan.expanded &&
    decide (plan.expanded.map (·.host.id)).Nodup && plan.policy.legal plan.replacement &&
    (plan.original.voters.any (·.id == plan.remove)) &&
    (plan.original :: plan.changes).all fun view => ({} :: plan.budget).all view.survives

end Plan

/-- One durable slot. The allocator serializes these updates for D and
keeps the slot charged until the new assignment takes over that charge. -/
structure Slot where
  spare : Store
  owner : Option Plan := none
  deriving DecidableEq, Repr

def Slot.reserve (slot : Slot) (plan : Plan) : Slot :=
  if slot.owner.isNone && slot.spare == plan.spare && plan.approved then
    { slot with owner := some plan }
  else slot

/-- The journal names the last membership step whose receipt was saved.
The learner saves its label and reports the prefix it has applied. -/
structure Journal where
  plan : Plan
  progress : Nat := 0
  retired : Bool := false
  deriving DecidableEq, Repr

structure Learner where
  operation : Nat
  store : Nat
  applied : Nat
  deriving DecidableEq, Repr

inductive Action where
  | startLearner | copy | waitForGroup | retire | done
  | change (expected proposed : View)
  | record (journal : Journal)
  deriving DecidableEq, Repr

def Learner.matchesPlan (disk : Learner) (plan : Plan) : Bool :=
  decide (disk.operation = plan.operation ∧ disk.store = plan.spare.id)

/-- Raft can commit both entries of one change while the planner is
away. Only a joint entry can lead straight to its final list. Match
that list, its operation, term and index against the whole plan. -/
def Journal.finishedChange (journal : Journal) (current : View) : Bool :=
  let changes := journal.plan.changes
  changes[journal.progress]?.any (·.joining.isSome) &&
    changes[journal.progress + 1]? == some current && current.joining.isNone

/-- Finish recording a lost reply before asking for more work. In a joint
configuration the group itself must finish the change. -/
def Journal.review (journal : Journal) (slot : Slot) (current : View)
    (learner : Option Learner) (committed : Nat) : Option Action :=
  let plan := journal.plan
  let next := plan.changes[journal.progress]?
  let expected := (plan.original :: plan.changes)[journal.progress]?

  if ¬ (slot.owner = some plan ∧ slot.spare = plan.spare ∧ plan.approved ∧
      (some current = expected ∨ some current = next ∨ journal.finishedChange current)) then none
  else if journal.retired then
    if next.isNone then some .done else none
  else match learner with
    | none => if current = journal.plan.original then some .startLearner else none
    | some disk =>
      if !disk.matchesPlan journal.plan then none
      else if disk.applied < committed then some .copy
      else if some current = next then
        some (.record { journal with progress := journal.progress + 1 })
      else if journal.finishedChange current then
        some (.record { journal with progress := journal.progress + 2 })
      else if current.joining.isSome then some .waitForGroup
      else match next with
        | none => some .retire
        | some proposed => some (.change current proposed)

end QuorumKit.Placement
