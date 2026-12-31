import QuorumKit.SegmentedLog.Replication
import QuorumKit.Specification.Consensus
import QuorumKit.Specification.ReplicatedLog

/-!
# Can a leader election lose an acknowledged append?

The metadata service orders changes of epoch. First show what its
consensus contract gives the data replicas. Then follow one log through
any sequence of disk events, commits and elections. The key invariant
is that every eligible disk covers the committed bytes. A newly eligible
disk proves this at join time. An old member already has the bytes.
-/

namespace QuorumKit.SegmentedLog.Replication.History
open Specification

variable {m next : Metadata} {epoch leader : Nat} {members : List Nat} {caught : Nat → Bool}

/-- Each decision fences requests from the preceding epoch. A repeated
request naming that epoch cannot install a second decision. -/
theorem fenced (applied : m.change epoch leader members caught = some next) :
    epoch = m.epoch ∧ next.epoch = epoch + 1 ∧ next.assigned = m.assigned ∧
    ∀ id peers ready, next.change epoch id peers ready = none := by
  unfold Metadata.change at applied
  split at applied <;> simp at applied
  rename_i checked
  subst next
  simp [Metadata.change, checked.1]

/-- The metadata group runs one consensus instance per change. Applying
its decision at two learners gives the same leader and in-sync set. The
host must validate proposals against the preceding committed metadata. -/
theorem decision {seen : List (Decision Nat Metadata)} {a b : Decision Nat Metadata}
    (safe : Consensus (fun value => ∃ id peers ready, m.change m.epoch id peers ready = some value) seen)
    (first : a ∈ seen) (second : b ∈ seen) :
    a.value = b.value ∧ a.value.epoch = m.epoch + 1 ∧ a.value.leader ∈ m.eligible := by
  obtain ⟨id, peers, ready, applied⟩ := safe.origin _ first
  refine ⟨safe.agreement _ first _ second, (fenced applied).2.1, ?_⟩
  unfold Metadata.change at applied
  split at applied <;> simp at applied
  rename_i checked
  rw [← applied]
  exact checked.2.1

variable {α : Type} {s t : State α} {data : List α}

/-- `data` is a proof witness. The algorithm reads the bytes from a
replica. Only the length travels across an election. -/
structure Backed (s : State α) (data : List α) : Prop where
  eligible : s.metadata.leader ∈ s.metadata.eligible
  size : data.length = s.high
  saved : ∀ id ∈ s.metadata.eligible, data <+: (s.copies id).saved

theorem Backed.read_disk (before : Backed s data) {id : Nat} (member : id ∈ s.metadata.eligible) :
    (s.copies id).saved.take s.high = data := by
  rw [← before.size, ← List.prefix_iff_eq_take.mp (before.saved id member)]

theorem Backed.bytes (before : Backed s data) : s.committed = data :=
  before.read_disk before.eligible

private theorem Backed.put (before : Backed s data) {id : Nat} {r : Replica α}
    (kept : id ∈ s.metadata.eligible → data <+: r.saved) : Backed (s.put id r) data := by
  refine ⟨before.eligible, before.size, fun peer member => ?_⟩
  by_cases same : peer = id
  · subst peer
    simpa [State.put] using kept member
  · simpa [State.put, same] using before.saved peer member

variable [DecidableEq α] {policy : Policy} {action : Action α} {count : Nat}

private theorem confirmed {id : Nat} (answer : s.confirms data id) :
    (s.copies id).online ∧ data <+: (s.copies id).saved := by
  have parts := (Bool.and_eq_true _ _).mp answer
  exact ⟨parts.1, of_decide_eq_true parts.2⟩

/-- A candidate can take office with the previous leader offline. It can
vouch for a joining replica using its own copy of the committed prefix. -/
theorem Backed.elect (before : Backed s data)
    (installed : s.configure epoch leader members = some t) : Backed t data := by
  simp only [State.configure, bind, Option.bind_eq_some_iff, Option.pure_def, Option.some.injEq] at installed
  obtain ⟨_, _, chosen, applied, rfl⟩ := installed
  unfold Metadata.change at applied
  split at applied <;> simp at applied
  rename_i checked
  obtain ⟨_, candidate, included, _, membersOk⟩ := checked
  subst chosen
  refine ⟨included, before.size, fun id member => ?_⟩

  -- Members that stayed eligible already had the prefix. Extract the
  -- sync evidence for everyone else from the admission check.
  have valid := List.all_eq_true.mp membersOk id member
  simp only [Bool.and_eq_true, Bool.or_eq_true, decide_eq_true_eq] at valid
  rcases valid.2 with old | fresh
  · exact before.saved id old
  · rw [before.read_disk candidate] at fresh
    exact (confirmed fresh).2

/-- Completion needs fresh replies from the entire current set, including
its leader. An in-memory fetch leaves the sender's saved list unchanged. -/
theorem completed (step : s.advance policy count = some t) :
    s.metadata.ready policy ∧ s.high < count ∧ t.high = count ∧
    ∀ id ∈ s.metadata.eligible, (s.copies id).online ∧ t.committed <+: (s.copies id).saved := by
  unfold State.advance at step
  split at step <;> simp at step
  rename_i checked
  subst t
  refine ⟨checked.1, checked.2.1, rfl, fun id member => ?_⟩
  exact confirmed (List.all_eq_true.mp checked.2.2.2 id member)

/-- Full replication waits for every assigned disk, even after an election
leaves some of them outside the in-sync set. -/
theorem all_saved (step : s.advance .all count = some t) (id : Nat) (assigned : id ∈ s.metadata.assigned) :
    (s.copies id).online ∧ t.committed <+: (s.copies id).saved := by
  have ready := (completed step).1
  simp only [Metadata.ready, Bool.and_eq_true, List.all_eq_true, decide_eq_true_eq] at ready
  exact (completed step).2.2.2 id (ready.2 id assigned)

/-- The in-sync rule needs replies from distinct disks. No replica may
contribute twice to the minimum. -/
theorem enough_saved {minimum : Nat} (step : s.advance (.inSync minimum) count = some t) :
    s.metadata.eligible.Nodup ∧ minimum ≤ s.metadata.eligible.length ∧
    ∀ id ∈ s.metadata.eligible, (s.copies id).online ∧ t.committed <+: (s.copies id).saved := by
  have ready := (completed step).1
  simp only [Metadata.ready, Bool.and_eq_true, decide_eq_true_eq] at ready
  exact ⟨ready.1.2, ready.2.2, (completed step).2.2.2⟩

/-- Disk actions can name an assigned replica that has fallen behind.
The old epoch cannot address even a disk that stayed in service. -/
theorem addressed (step : s.step policy epoch action = some t) :
    epoch = s.metadata.epoch ∧ action.addressed s.metadata.assigned := by
  unfold State.step at step
  split at step
  · contradiction
  · rename_i allowed
    simpa using allowed

theorem admitted {record : α} (step : s.step policy epoch (.append record) = some t) :
    epoch = s.metadata.epoch ∧ s.metadata.ready policy ∧ s.primary.online := by
  have current := (addressed step).1
  simp [State.step, current, Action.addressed] at step
  exact ⟨current, step.1⟩

private theorem Backed.advance (before : Backed s data)
    (step : s.advance policy count = some t) : Backed t t.committed ∧ data <+: t.committed := by
  have answers := (completed step).2.2.2
  unfold State.advance at step
  split at step <;> simp at step
  rename_i checked
  subst t

  -- `take` cannot shorten the proposed count. The leader synced that
  -- many records. The old and new prefixes come from this same disk.
  have size : (s.primary.saved.take count).length = count :=
    by rw [List.length_take, Nat.min_eq_left checked.2.2.1]
  refine ⟨⟨before.eligible, size, fun id member => (answers id member).2⟩, ?_⟩
  exact List.prefix_of_prefix_length_le (before.saved _ before.eligible)
    (List.take_prefix count s.primary.saved) (by
      change data.length ≤ (s.primary.saved.take count).length
      rw [before.size, size]
      exact Nat.le_of_lt checked.2.1)

omit [DecidableEq α] in
private theorem unchanged (after : Backed t data) : Backed t t.committed ∧ data <+: t.committed := by
  rw [after.bytes]
  exact ⟨after, List.prefix_rfl⟩

/-- Every action preserves the old committed records. Only `advance`
needs a new witness. Truncation checks the cut on each eligible disk. -/
theorem Backed.step (before : Backed s data) (step : s.step policy epoch action = some t) :
    Backed t t.committed ∧ data <+: t.committed := by
  unfold State.step at step
  split at step
  · contradiction
  cases action with
  | advance => exact before.advance step
  | configure => exact unchanged (before.elect step)
  | append =>
    dsimp only at step
    split at step <;> simp at step
    subst t
    exact unchanged (before.put (before.saved _))
  | fetch =>
    dsimp only [State.fetch] at step
    split at step <;> simp at step
    subst t
    exact unchanged (before.put (before.saved _))
  | sync id =>
    dsimp only at step
    split at step <;> simp at step
    subst t
    exact unchanged (before.put fun member => (before.saved id member).trans (List.prefix_append _ _))
  | crash | restart =>
    cases step
    exact unchanged (before.put (before.saved _))
  | truncate id cut =>
    dsimp only at step
    split at step <;> simp at step
    rename_i checked
    subst t
    apply unchanged
    apply before.put
    intro member
    have fits := checked.2.2.2.resolve_left (fun absent => absent member)
    apply List.prefix_of_prefix_length_le (before.saved id member) (List.take_prefix cut _)
    rw [before.size, List.length_take, Nat.min_eq_left checked.2.2.1]
    exact fits

/-- Keep each observed prefix even if the producer never heard the reply.
A rejected step leaves the state and all earlier observations alone. -/
inductive Run (policy : Policy) : State α → List (List α) → Prop where
  | start {initial : State α} {id : Nat} {peers : List Nat}
      (opened : State.start id peers = some initial) : Run policy initial []
  | move {s t : State α} {observed : List (List α)} {epoch : Nat} {action : Action α}
      (prior : Run policy s observed) (accepted : s.step policy epoch action = some t) :
      Run policy t (t.committed :: observed)

variable {observed : List (List α)}

/-- Induct on the execution. At a new commit, extend the prefix witnesses
for all earlier readers by the suffix saved in this step. -/
theorem Run.survives (run : Run policy s observed) :
    Backed s s.committed ∧ ∀ earlier ∈ observed, earlier <+: s.committed := by
  induction run with
  | start opened =>
    simp [State.start, guard, Option.bind_eq_some_iff] at opened
    obtain ⟨_, rfl⟩ := opened
    exact ⟨⟨List.mem_cons_self, rfl, fun _ _ => List.nil_prefix⟩, by simp⟩
  | move _ accepted prior =>
    obtain ⟨after, extendsOld⟩ := prior.1.step accepted
    refine ⟨after, fun earlier member => ?_⟩
    rcases List.mem_cons.mp member with rfl | old
    · exact List.prefix_rfl
    · exact (prior.2 earlier old).trans extendsOld

/-- A successful read on the new leader includes the old committed record
at the same offset. The producer need never have received the reply. -/
theorem Run.read (run : Run policy s observed) {old current : List α} {offset : Nat} {value : α}
    (seen : old ∈ observed) (saved : old[offset]? = some value) (reply : s.read = some current) :
    current[offset]? = some value := by
  unfold State.read at reply
  split at reply <;> simp at reply
  subst current

  obtain ⟨suffix, extendsOld⟩ := run.survives.2 old seen
  have fits := (List.getElem?_eq_some_iff.mp saved).choose
  rw [← extendsOld, List.getElem?_append_left fits, saved]

/-- Both policies meet the same observation contract. Each list is a
prefix of the last leader's disk, so the shorter one fits the longer. -/
theorem Run.agreement (run : Run policy s observed) : PrefixAgreement observed := by
  intro a left b right
  have covered := run.survives.2
  rcases Nat.le_total a.length b.length with shorter | shorter
  · exact .inl (List.prefix_of_prefix_length_le (covered a left) (covered b right) shorter)
  · exact .inr (List.prefix_of_prefix_length_le (covered b right) (covered a left) shorter)

end QuorumKit.SegmentedLog.Replication.History
