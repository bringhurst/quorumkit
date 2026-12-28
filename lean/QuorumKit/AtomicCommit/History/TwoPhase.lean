import QuorumKit.AtomicCommit.TwoPhase
import QuorumKit.Specification.AtomicCommit

/-!
# Why does the decision survive a crash after the first reply?

The coordinator has told west. A restart reads the same slot. The
prepare records that justified commit still exist at both groups.
Each step below changes at most one durable record. A dropped packet
or a restart leaves the records alone.
-/

namespace QuorumKit.AtomicCommit.History

variable {transaction : Transaction} {inbox : List Reply}

/-- Find the actual prepare reply for each participant. -/
theorem prepared (picked : transaction.pick inbox = some .commit) :
    ∀ group ∈ transaction.groups, Reply.mk transaction group .prepared ∈ inbox := by
  unfold Transaction.pick at picked
  split at picked
  · split at picked
    · contradiction
    · split at picked
      · rename_i all
        simpa using all
      · contradiction
  · contradiction

structure Journal where
  part : Nat → Participant := fun _ => {}
  decision : Option Outcome := none

def Journal.learned (journal : Journal) (group : Nat) := (journal.part group).learned

def Journal.update (journal : Journal) (group : Nat) (disk : Participant) : Journal :=
  { journal with part := fun otherGroup => if otherGroup = group then disk else journal.part otherGroup }

/-- Votes and decisions are durable before sending. The inbox can hold
old replies for other transactions and repeated replies for this one. -/
inductive Step (transaction : Transaction) (journal : Journal) : Journal → Prop where
  | prepare (group : Nat) (request : Transaction) (vote : Vote) :
      Step transaction journal (journal.update group ((journal.part group).prepare transaction request group vote))
  | decide (replies : List Reply)
      (authentic : ∀ group vote, Reply.mk transaction group vote ∈ replies → (journal.part group).vote = some vote) :
      Step transaction journal { journal with decision := transaction.decide journal.decision replies }
  | tell (group : Nat) (outcome : Outcome) (saved : journal.decision = some outcome) :
      Step transaction journal
        (journal.update group ((journal.part group).tell transaction transaction group outcome))
  | restart : Step transaction journal journal

variable {journal updated : Journal}

structure Safe (transaction : Transaction) (journal : Journal) : Prop where
  member : ∀ group outcome, journal.learned group = some outcome → group ∈ transaction.groups
  follows : ∀ group outcome, journal.learned group = some outcome → journal.decision = some outcome
  ready : journal.decision = some .commit → ∀ group ∈ transaction.groups, (journal.part group).vote = some .prepared

theorem start (transaction : Transaction) : Safe transaction {} := by
  constructor <;> simp [Journal.learned]

theorem Step.stable (step : Step transaction journal updated) :
    Specification.Stable journal.learned updated.learned := by
  intro otherGroup outcome prior
  cases step with
  | restart | decide => exact prior
  | prepare group request vote =>
    by_cases sameGroup : otherGroup = group
    · subst group
      simp [Journal.learned] at prior
      simp [Journal.learned, Journal.update, Participant.prepare, prior]
    · simpa [Journal.learned, Journal.update, sameGroup] using prior
  | tell group outcome saved =>
    by_cases sameGroup : otherGroup = group
    · subst group
      simp [Journal.learned] at prior
      simp [Journal.learned, Journal.update, Participant.tell, prior]
    · simpa [Journal.learned, Journal.update, sameGroup] using prior

/-- Only a delivery to a participant can add an answer. -/
private theorem learned_after_tell {group otherGroup : Nat} {outcome otherOutcome : Outcome}
    (told : (journal.update group ((journal.part group).tell transaction transaction group outcome)).learned
      otherGroup = some otherOutcome) :
    journal.learned otherGroup = some otherOutcome ∨ (otherGroup ∈ transaction.groups ∧ outcome = otherOutcome) := by
  simp only [Journal.learned, Journal.update, Participant.tell] at told
  split at told
  · subst otherGroup
    split at told
    · rename_i checked
      exact .inr ⟨checked.2.2.1, Option.some.inj told⟩
    · exact .inl told
  · exact .inl told

theorem Step.safe (before : Safe transaction journal) (step : Step transaction journal updated) :
    Safe transaction updated := by
  cases step with
  | restart => exact before
  | prepare group request vote =>
    have same : (journal.update group ((journal.part group).prepare transaction request group vote)).learned =
        journal.learned := by
      funext otherGroup
      by_cases sameGroup : otherGroup = group
      · subst group
        simp [Journal.learned, Journal.update, Participant.prepare]
        split <;> rfl
      · simp [Journal.learned, Journal.update, sameGroup]

    constructor
    · rw [same]
      exact before.member
    · rw [same]
      exact before.follows
    · intro committed otherGroup member
      have prior := before.ready committed otherGroup member
      by_cases sameGroup : otherGroup = group
      · subst group
        simp [Journal.update, Participant.prepare, prior]
      · simp [Journal.update, sameGroup, prior]
  | decide replies authentic =>
    refine ⟨before.member, ?_, ?_⟩
    · intro group outcome told
      have saved := before.follows group outcome told
      simp [Transaction.decide, saved]
    · intro committed group member
      cases old : journal.decision with
      | some outcome =>
        have alreadyCommitted : journal.decision = some .commit := by
          simpa [Transaction.decide, old] using committed
        exact before.ready alreadyCommitted group member
      | none =>
        have picked : transaction.pick replies = some .commit := by
          simpa [Transaction.decide, old] using committed
        exact authentic group _ (prepared picked group member)
  | tell group outcome saved =>
    constructor
    · intro otherGroup otherOutcome told
      rcases learned_after_tell told with earlier | ⟨member, _⟩
      · exact before.member _ _ earlier
      · exact member
    · intro otherGroup otherOutcome told
      rcases learned_after_tell told with earlier | ⟨_, rfl⟩
      · exact before.follows _ _ earlier
      · exact saved
    · intro commit otherGroup member
      have prior := before.ready commit otherGroup member
      by_cases sameGroup : otherGroup = group
      · subst group
        simp [Journal.update, Participant.tell]
        split <;> exact prior
      · simp [Journal.update, sameGroup, prior]

/-- The saved decision connects any two learners, even after recovery. -/
theorem Safe.contract (safe : Safe transaction journal) :
    Specification.AtomicCommit .commit transaction.groups (fun group => (journal.part group).vote = some .prepared)
      journal.learned := by
  refine ⟨safe.member, ?_, fun group learned => safe.ready (safe.follows group _ learned)⟩
  intro group otherGroup outcome otherOutcome left right
  exact Option.some.inj ((safe.follows group outcome left).symm.trans (safe.follows otherGroup otherOutcome right))

inductive Run (transaction : Transaction) (first : Journal) : Journal → Prop where
  | now : Run transaction first first
  | save {previous next} (earlier : Run transaction first previous) (step : Step transaction previous next) :
      Run transaction first next

/-- Start at any safe point, including a recovered image. -/
theorem Run.preserve (run : Run transaction journal updated) (before : Safe transaction journal) :
    Safe transaction updated ∧ Specification.Stable journal.learned updated.learned := by
  induction run with
  | now => exact ⟨before, fun _ _ learned => learned⟩
  | save _ step prior => exact ⟨step.safe prior.1, prior.2.trans step.stable⟩

end QuorumKit.AtomicCommit.History
