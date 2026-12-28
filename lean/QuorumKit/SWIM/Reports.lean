import QuorumKit.SWIM.Probe

/-!
# Can C answer a suspicion twice?

A and B both suspect C at incarnation 7. C answers the first report
with 8. By the time the second arrives, C has already answered it.

See SWIM §4.2 and Lifeguard §III, note 3. We follow Lifeguard in
letting C refute a dead report. We also give an orderly leave the
last word at its incarnation. Only C can announce its own arrival,
advance its incarnation or leave. Peers can relay those reports.

The host authenticates honest peers and checks node identities before
passing on gossip. Use a fresh node ID after a restart or leave. Keep
old rows for as long as a report about the old node can arrive.
-/

namespace QuorumKit.SWIM

inductive Health where
  | alive
  | suspect
  | dead
  | left
  deriving DecidableEq, Repr

/-- Break ties only within one incarnation. -/
def Health.rank : Health → Nat
  | .alive => 0
  | .suspect => 1
  | .dead => 2
  | .left => 3

def Health.ofRank : Nat → Option Health
  | 0 => some .alive
  | 1 => some .suspect
  | 2 => some .dead
  | 3 => some .left
  | _ => none

structure Report where
  subject : Node
  incarnation : Nat
  state : Health
  deriving DecidableEq, Repr

def Report.supersedes (news old : Report) : Bool :=
  decide (news.subject = old.subject ∧
    (old.incarnation < news.incarnation ∨
      (old.incarnation = news.incarnation ∧ old.state.rank < news.state.rank)))

/-- The local node owns its incarnation. Leaving ends this identity. -/
structure Owner where
  node : Node
  incarnation : Nat
  left : Bool
  deriving DecidableEq, Repr

namespace Owner

def join (fresh : Node) : Owner := ⟨fresh, 0, false⟩

def leave (owner : Owner) : Owner := { owner with left := true }

def report (owner : Owner) : Report :=
  ⟨owner.node, owner.incarnation, if owner.left then .left else .alive⟩

def refute (owner : Owner) (news : Report) : Owner :=
  if owner.left = false ∧ news.subject = owner.node ∧ news.incarnation = owner.incarnation ∧
      (news.state = .suspect ∨ news.state = .dead) then
    { owner with incarnation := owner.incarnation + 1 }
  else owner

end Owner

structure Alarm where
  observer : Node
  subject : Node
  incarnation : Nat
  due : Nat
  deriving DecidableEq, Repr

/-- One observer's row for one other node. Only the report travels.
The observer starts its own clock when it learns of a suspicion. -/
structure View where
  observer : Node
  report : Report
  observedAt : Nat
  grace : Nat
  deriving DecidableEq, Repr

namespace View

/-- A late join announcement might arrive after the leave. Start the
row with the first report the host receives, even a tombstone. -/
def watch (observer : Node) (now grace : Nat) (first : Report) : Option View := do
  guard (observer ≠ first.subject ∧ 0 < grace)
  return ⟨observer, first, now, grace⟩

def alarm (view : View) : Option Alarm :=
  if view.report.state = .suspect then
    some ⟨view.observer, view.report.subject, view.report.incarnation, view.observedAt + view.grace⟩
  else none

/-- A duplicate cannot buy another grace period. -/
def merge (view : View) (now : Nat) (news : Report) : View :=
  if view.observedAt ≤ now ∧ news.supersedes view.report then
    { view with report := news, observedAt := now }
  else view

/-- Remember the incarnation at probe start. A miss for 7 can arrive
once C has announced 8. An ACK alone never advances C's incarnation. -/
def observe (view : View) (sampled : Nat) (result : Observation) : View :=
  if result.probe.observer = view.observer ∧ sampled = view.report.incarnation ∧
      result.outcome = .missed then
    view.merge result.observedAt ⟨result.probe.subject, sampled, .suspect⟩
  else view

/-- Run the host's saved alarm against the current row. -/
def expire (view : View) (now : Nat) (token : Alarm) : View :=
  if view.alarm = some token ∧ token.due ≤ now then
    view.merge now { view.report with state := .dead }
  else view

end View
end QuorumKit.SWIM
