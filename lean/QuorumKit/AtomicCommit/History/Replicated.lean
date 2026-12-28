import QuorumKit.AtomicCommit.History.TwoPhase
import QuorumKit.AtomicCommit.Replicated
import QuorumKit.Specification.Consensus

/-!
# Can two leaders announce different outcomes?

The first leader saw a rejection from west. The next heard that both
groups prepared. For Paxos Commit, inspect the two announcements for
west's slot. Consensus rules out the pair. A replicated coordinator
needs that argument just once, for its one decision slot.
-/

namespace QuorumKit.AtomicCommit.History
open Specification (Consensus Decision)

variable {transaction : Transaction} {ready : Nat → Prop} {inbox : List Reply}
  {group : Nat}

/-- A notice needs a decision and evidence that all groups prepared
before a commit. Each observer may still be missing some replies. -/
structure Evidence (transaction : Transaction) (ready : Nat → Prop) (known : Outcome → Prop) : Prop where
  same : ∀ outcome otherOutcome, known outcome → known otherOutcome → outcome = otherOutcome
  valid : known .commit → ∀ group ∈ transaction.groups, ready group

theorem Evidence.contract {known : Outcome → Prop} (evidence : Evidence transaction ready known)
    {learned : Nat → Option Outcome}
    (notices : ∀ group outcome, learned group = some outcome → group ∈ transaction.groups ∧ known outcome) :
    Specification.AtomicCommit .commit transaction.groups ready learned := by
  refine ⟨fun group outcome heard => (notices _ _ heard).1, ?_,
    fun group heard => evidence.valid (notices _ _ heard).2⟩
  intro group otherGroup outcome otherOutcome first second
  exact evidence.same _ _ (notices _ _ first).2 (notices _ _ second).2

/-- Every fresh commit proposal needs an authentic yes from each group. -/
def Proposed (transaction : Transaction) (ready : Nat → Prop) (proposal : Proposal) : Prop :=
  ∃ inbox, transaction.propose inbox = some proposal ∧
    ∀ group, Reply.mk transaction group .prepared ∈ inbox → ready group

theorem replicated {heard : List (Decision Nat Proposal)}
    (agreed : Consensus (Proposed transaction ready) heard) :
    Evidence transaction ready (fun outcome => ∃ decision ∈ heard, decision.value = ⟨transaction, outcome⟩) := by
  constructor
  · rintro outcome otherOutcome ⟨first, firstSeen, left⟩ ⟨second, secondSeen, right⟩
    exact (Proposal.mk.inj (left.symm.trans ((agreed.agreement first firstSeen second secondSeen).trans right))).2
  · rintro ⟨decision, announced, same⟩ group member
    obtain ⟨votes, chosen, valid⟩ := agreed.origin decision announced
    rw [same] at chosen
    unfold Transaction.propose at chosen
    cases pick : transaction.pick votes with
    | none => simp [pick] at chosen
    | some result =>
      simp [pick] at chosen
      subst result
      exact valid group (prepared pick group member)

/-- A fresh ballot can propose an abort. A yes must come from the
participant's own durable vote. The host checks the slot name. -/
def Allowed (transaction : Transaction) (ready : Nat → Prop) (group : Nat) (reply : Reply) : Prop :=
  reply.transaction = transaction ∧ reply.group = group ∧ (reply.vote = .prepared → ready group)

theorem offered {disk : Participant} {reply : Reply} (offered : disk.offer transaction group = some reply)
    (saved : disk.vote = some .prepared → ready group) : Allowed transaction ready group reply := by
  unfold Participant.offer at offered
  split at offered <;> simp at offered
  obtain ⟨vote, recorded, rfl⟩ := offered
  refine ⟨rfl, rfl, fun yes => saved ?_⟩
  exact recorded.trans (congrArg some yes)

theorem fallback (transaction : Transaction) (ready : Nat → Prop) (group : Nat) :
    Allowed transaction ready group (transaction.fallback group) := ⟨rfl, rfl, by simp [Transaction.fallback]⟩

abbrev Slots := Nat → List (Decision Nat Reply)

/-- Each announcement in a leader's inbox must have come from the
consensus instance for its participant. -/
def Learned (transaction : Transaction) (slots : Slots) (result : Outcome) : Prop :=
  ∃ inbox, transaction.pick inbox = some result ∧
    ∀ reply ∈ inbox, ∃ decision ∈ slots reply.group, decision.value = reply

private theorem rejected (picked : transaction.pick inbox = some .abort) :
    ∃ group ∈ transaction.groups, Reply.mk transaction group .rejected ∈ inbox := by
  unfold Transaction.pick at picked
  split at picked
  · split at picked
    · rename_i any
      simpa using any
    · split at picked <;> contradiction
  · contradiction

variable {slots : Slots}

theorem blocks (member : group ∈ transaction.groups)
    (agreed : Consensus (Allowed transaction ready group) (slots group))
    {second : Decision Nat Reply} (secondSeen : second ∈ slots group)
    (no : second.value = transaction.fallback group) :
    ¬ Learned transaction slots .commit := by
  rintro ⟨votes, commit, first⟩
  obtain ⟨first, firstSeen, left⟩ := first _ (prepared commit group member)
  have same := agreed.agreement first firstSeen second secondSeen
  simp [left, no, Transaction.fallback] at same

private theorem conflict
    (agreed : ∀ group ∈ transaction.groups, Consensus (Allowed transaction ready group) (slots group))
    (yes : Learned transaction slots .commit) (no : Learned transaction slots .abort) : False := by
  obtain ⟨votes, abort, second⟩ := no
  obtain ⟨group, member, against⟩ := rejected abort
  obtain ⟨second, secondSeen, right⟩ := second _ against
  exact blocks member (agreed group member) secondSeen right yes

theorem paxosCommit
    (agreed : ∀ group ∈ transaction.groups, Consensus (Allowed transaction ready group) (slots group)) :
    Evidence transaction ready (Learned transaction slots) := by
  constructor
  · intro outcome otherOutcome knownFirst knownSecond
    cases outcome <;> cases otherOutcome
    · rfl
    · exact False.elim (conflict agreed knownFirst knownSecond)
    · exact False.elim (conflict agreed knownSecond knownFirst)
    · rfl
  · rintro ⟨votes, picked, sent⟩ group member
    obtain ⟨decision, announced, same⟩ := sent _ (prepared picked group member)
    have origin := (agreed group member).origin decision announced
    rw [same] at origin
    exact origin.2.2 rfl

end QuorumKit.AtomicCommit.History
