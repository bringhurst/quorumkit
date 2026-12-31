import QuorumKit.SegmentedLog.Directory

/-!
# Which operation should the next coordinator finish?

The metadata group keeps one slot per segment. Once it commits an
intent, a replica can fence the old writer. From then on recovery must
finish the roll. The coordinator can lose its inbox at any step.
-/

namespace QuorumKit.SegmentedLog

/-- The operation ID belongs to the source segment. A retry must name
that segment, its assignment and the same successor participants. -/
structure Plan where
  operation : Nat
  source : Segment
  writer : Nat
  copies : List Nat
  deriving DecidableEq, Repr

/-- Each step updates the metadata slot in one consensus decision.
Each replica sends a report after saving its fence. -/
structure Roll (Value : Type) where
  plan : Plan
  entry : Entry Value
  deriving DecidableEq, Repr

namespace Roll
variable {Value : Type}

/-- Compare the full assignment before reserving an empty slot. The
metadata service serializes this comparison and the save. -/
def beginRoll (current : Segment) (plan : Plan) : Option (Roll Value) :=
  if current = plan.source ∧ current.valid ∧ (current.successor 0 plan.writer plan.copies).valid then
    some ⟨plan, .closing⟩
  else none

/-- Reopening a slot never rewrites an earlier choice of successor. -/
def reserve (current : Segment) (slot : Option (Roll Value)) (request : Plan) : Option (Roll Value) :=
  match slot with
  | none => beginRoll current request
  | some task => if current = request.source ∧ task.plan = request then some task else none

/-- Read the committed slot before issuing work. A missing report can
always be requested again from the same fenced disk. -/
inductive Work where
  | fence
  | publishLink
  | done (next : Segment)
  deriving DecidableEq, Repr

def resume (task : Roll Value) : Option Work :=
  match task.entry with
  | .active => none
  | .closing => some .fence
  | .sealed _ none => some .publishLink
  | .sealed _ (some next) => some (.done next)

/-- This step is local to the replica. Persist the returned image before
making the report available to the coordinator. -/
def fence (task : Roll Value) {segment : Segment} {peer : Nat} (disk : Disk segment peer Value) :
    Option (Disk segment peer Value × Report Value) :=
  if task.resume = some .fence then disk.freeze task.plan.source else none

variable [DecidableEq Value]

/-- The metadata group checks the operation again when the report
arrives. A delayed report after publication leaves the slot untouched. -/
def publish (task : Roll Value) (request : Plan) (reports : List (Report Value)) : Roll Value :=
  if task.plan = request then
    { task with entry := task.entry.apply task.plan.source request.source (.publish reports) }
  else task

/-- Reuse the writer and roster from the intent. The published length
determines the first offset, even if the coordinator has since restarted. -/
def link (task : Roll Value) (request : Plan) : Roll Value :=
  if task.plan = request then
    { task with entry := task.entry.apply task.plan.source request.source (.roll request.writer request.copies) }
  else task

end Roll
end QuorumKit.SegmentedLog
