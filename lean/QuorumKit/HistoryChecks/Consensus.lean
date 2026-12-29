/-!
# Did two learners announce the same winner?

Record the proposals for one drawing and what correct learners
announced. Bob can hear the same news twice. If he announces twice,
point to his learner ID. The host identifies correct learners.
-/

namespace QuorumKit.HistoryChecks.Consensus

structure Announcement (Value : Type) where
  learner : Nat
  value : Value
  deriving DecidableEq, Repr

inductive Conflict where
  | repeated (learner : Nat)
  | unproposed (learner : Nat)
  | disagreement (first second : Nat)
  deriving DecidableEq, Repr

def repeated : List Nat → Option Conflict
  | [] => none
  | learner :: rest => if learner ∈ rest then some (.repeated learner) else repeated rest

def check {Value : Type} [DecidableEq Value] (proposals : List Value)
    (announcements : List (Announcement Value)) : Option Conflict :=
  repeated (announcements.map Announcement.learner) <|>
    announcements.findSome? fun first =>
      if first.value ∉ proposals then some (.unproposed first.learner)
      else announcements.findSome? fun second =>
        if first.value = second.value then none else some (.disagreement first.learner second.learner)

end QuorumKit.HistoryChecks.Consensus
