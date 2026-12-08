import QuorumKit.ClusterHistory.SequentialClient

/-!
# Replay one sequence of client calls

Visit committed indexes in order. Put the write at that index first.
Then put all the reads that observed that index. A barrier does not
change the value. A pending write is included if its entry committed.
The order of reads within one index does not affect their answers.
-/

namespace QuorumKit.ClusterHistory.Client

structure ReadObservation (α : Type) where
  id : Nat
  index : Nat
  value : α
  deriving DecidableEq

def Reply.observation (reply : Reply α) : Option (ReadObservation α) :=
  match reply.result with
  | .written => none
  | .value value => some ⟨reply.id, reply.index, value⟩

inductive Scheduled (α : Type) where
  | write (index command : Nat)
  | read (read : ReadObservation α)
  deriving DecidableEq

def Scheduled.call : Scheduled α → Operation
  | .write _ command => .write command
  | .read _ => .read

def Scheduled.answer : Scheduled α → Result α
  | .write _ _ => .written
  | .read observation => .value observation.value

def Scheduled.index : Scheduled α → Nat
  | .write index _ => index
  | .read observation => observation.index

private def readsAt (reads : List (ReadObservation α)) (index : Nat) : List (Scheduled α) :=
  (reads.filter fun read => read.index == index).map .read

private def writeAt (entry : Entry) (index : Nat) : List (Scheduled α) :=
  match entry.command with
  | 0 => []
  | command + 1 => [.write index command]

/-- `offset` is the number of entries before this slice of the log. -/
def scheduleFrom (reads : List (ReadObservation α)) (offset : Nat) : List Entry → List (Scheduled α)
  | [] => []
  | entry :: rest =>
    (writeAt entry (offset + 1) ++ readsAt reads (offset + 1)) ++ scheduleFrom reads (offset + 1) rest

def State.schedule (state : State α) : List (Scheduled α) :=
  scheduleFrom (state.replies.filterMap Reply.observation) 0 (committedEntries state.app.cluster.commits)

private theorem read_not_in_writeAt {entry index} {observation : ReadObservation α} :
    Scheduled.read observation ∉ writeAt entry index := by
  unfold writeAt
  split <;> simp

private theorem read_mem_readsAt {reads index} {observation : ReadObservation α} :
    Scheduled.read observation ∈ readsAt reads index ↔ observation ∈ reads ∧ observation.index = index := by
  simp [readsAt]

theorem read_mem_scheduleFrom {reads offset entries} {observation : ReadObservation α} :
    Scheduled.read observation ∈ scheduleFrom reads offset entries ↔
      observation ∈ reads ∧ offset < observation.index ∧ observation.index ≤ offset + entries.length := by
  induction entries generalizing offset with
  | nil => simp [scheduleFrom]
  | cons entry rest ih =>
    simp only [scheduleFrom, List.mem_append, read_not_in_writeAt, false_or, read_mem_readsAt, ih, List.length_cons]
    constructor
    · rintro (⟨member, index⟩ | ⟨member, past, fits⟩) <;> exact ⟨member, by omega, by omega⟩
    · rintro ⟨member, past, fits⟩
      by_cases same : observation.index = offset + 1
      · exact Or.inl ⟨member, same⟩
      · exact Or.inr ⟨member, by omega, by omega⟩

/-- Place every answered read, including reads that share an index. -/
theorem Reached.read_is_scheduled {voters} {machine : Machine α} {state reply observation}
    (reached : Reached voters machine state) (recorded : reply ∈ state.replies)
    (observed : reply.observation = some observation) : Scheduled.read observation ∈ state.schedule := by
  obtain ⟨_, completed⟩ := reached.completed_replies recorded
  have sameIndex : observation.index = reply.index := by
    cases result : reply.result <;> simp [Reply.observation, result] at observed
    subst observation
    rfl
  apply read_mem_scheduleFrom.mpr
  rw [sameIndex]
  exact ⟨List.mem_filterMap.mpr ⟨reply, recorded, observed⟩, by simpa using completed.1⟩

private theorem write_mem_writeAt {entry : Entry} {index position value : Nat} :
    (Scheduled.write position value : Scheduled α) ∈ writeAt entry index ↔
      position = index ∧ entry.command = value + 1 := by
  unfold writeAt
  cases entry.command <;> simp [eq_comm]

private theorem write_not_in_readsAt {reads : List (ReadObservation α)} {index position value : Nat} :
    Scheduled.write position value ∉ readsAt reads index := by
  simp [readsAt]

/-- A scheduled write occurs at its committed index. This includes writes
without a reply. -/
theorem write_mem_scheduleFrom {reads : List (ReadObservation α)} {entries : List Entry}
    {offset index value : Nat} :
    Scheduled.write index value ∈ scheduleFrom reads offset entries ↔
      ∃ slot entry, entries[slot]? = some entry ∧ entry.command = value + 1 ∧ index = offset + slot + 1 := by
  induction entries generalizing offset with
  | nil => simp [scheduleFrom]
  | cons head rest ih =>
    simp only [scheduleFrom, List.mem_append, write_mem_writeAt, write_not_in_readsAt, or_false, ih]
    constructor
    · rintro (⟨position, command⟩ | ⟨slot, entry, committed, command, position⟩)
      · exact ⟨0, head, rfl, command, by omega⟩
      · exact ⟨slot + 1, entry, committed, command, by omega⟩
    · rintro ⟨slot, entry, committed, command, position⟩
      cases slot with
      | zero =>
        have same := Option.some.inj committed
        subst head
        exact Or.inl ⟨by omega, command⟩
      | succ slot => exact Or.inr ⟨slot, entry, committed, command, by omega⟩

private theorem batch_index {reads entry index} {event : Scheduled α}
    (member : event ∈ writeAt entry index ++ readsAt reads index) : event.index = index := by
  rcases List.mem_append.mp member with written | observed
  · unfold writeAt at written
    split at written <;> simp at written
    subst event
    rfl
  · unfold readsAt at observed
    obtain ⟨read, selected, rfl⟩ := List.mem_map.mp observed
    exact beq_iff_eq.mp (List.mem_filter.mp selected).2

theorem schedule_index_range {reads offset entries} {event : Scheduled α}
    (member : event ∈ scheduleFrom reads offset entries) : offset < event.index ∧ event.index ≤ offset + entries.length := by
  induction entries generalizing offset with
  | nil => simp [scheduleFrom] at member
  | cons entry rest ih =>
    rw [scheduleFrom, List.mem_append] at member
    rw [List.length_cons]
    rcases member with first | later
    · have same := batch_index first
      omega
    · have ⟨past, fits⟩ := ih later
      omega

/-- The sequential run visits committed indexes in order. -/
theorem schedule_ordered (reads : List (ReadObservation α)) (offset : Nat) (entries : List Entry) :
    (scheduleFrom reads offset entries).Pairwise (fun earlier later => earlier.index ≤ later.index) := by
  induction entries generalizing offset with
  | nil => exact .nil
  | cons entry rest ih =>
    rw [scheduleFrom, List.pairwise_append]
    refine ⟨List.pairwise_of_forall_mem_list ?_, ih (offset + 1), ?_⟩
    · intro left inLeft right inRight
      simp only [batch_index inLeft, batch_index inRight, Nat.le_refl]
    · intro left inLeft right inRight
      rw [batch_index inLeft]
      exact Nat.le_of_lt (schedule_index_range inRight).1

theorem schedule_nodup {reads : List (ReadObservation α)} (distinct : reads.Nodup)
    (offset : Nat) (entries : List Entry) : (scheduleFrom reads offset entries).Nodup := by
  induction entries generalizing offset with
  | nil => exact List.nodup_nil
  | cons entry rest ih =>
    rw [scheduleFrom, List.nodup_append]
    refine ⟨?_, ih (offset + 1), ?_⟩
    · have observations : (readsAt reads (offset + 1)).Nodup := by
        unfold readsAt
        exact (distinct.filter _).map _ (fun _ _ different same => different (Scheduled.read.inj same))
      unfold writeAt
      cases entry.command with
      | zero => exact observations
      | succ value => exact List.nodup_cons.mpr ⟨write_not_in_readsAt, observations⟩
    · intro left first right later same
      subst right
      have position := batch_index first
      have past := (schedule_index_range later).1
      omega

theorem Machine.execute_append {machine : Machine α} (first next : List Operation) (state : α) :
    machine.executeAll state (first ++ next) =
      let (middle, firstAnswers) := machine.executeAll state first
      let (last, nextAnswers) := machine.executeAll middle next
      (last, firstAnswers ++ nextAnswers) := by
  induction first generalizing state with
  | nil => rfl
  | cons call rest ih => cases call <;> simp [Machine.executeAll, Machine.execute, ih]

private theorem execute_at_index {machine : Machine α} (reads : List (ReadObservation α))
    (entry : Entry) (index : Nat) (state : α)
    (agrees : ∀ read ∈ reads, read.index = index → read.value = machine.apply state entry) :
    machine.executeAll state (((writeAt entry index : List (Scheduled α)) ++ readsAt reads index).map Scheduled.call) =
      (machine.apply state entry, ((writeAt entry index : List (Scheduled α)) ++ readsAt reads index).map Scheduled.answer) := by
  have readBatch : ∀ batch : List (ReadObservation α),
      (∀ read ∈ batch, read.value = machine.apply state entry) →
      machine.executeAll (machine.apply state entry) (batch.map (fun _ => .read)) =
        (machine.apply state entry, batch.map (fun read => .value read.value)) := by
    intro batch sameValue
    induction batch with
    | nil => rfl
    | cons read rest ih =>
      have head := sameValue read List.mem_cons_self
      have tail := ih (fun other member => sameValue other (List.mem_cons_of_mem _ member))
      simp [Machine.executeAll, Machine.execute, head, tail]
  have batch := readBatch (reads.filter fun read => read.index == index) (by
    intro read member
    obtain ⟨inReads, sameIndex⟩ := List.mem_filter.mp member
    exact agrees read inReads (beq_iff_eq.mp sameIndex))
  cases entry with
  | mk term command =>
    cases command with
    | zero =>
      simpa [writeAt, readsAt, Scheduled.call, Scheduled.answer, List.map_map, Function.comp_def, Machine.apply] using batch
    | succ command =>
      simp [writeAt, readsAt, Scheduled.call, Scheduled.answer, List.map_map, Function.comp_def,
        Machine.executeAll, Machine.execute, Machine.apply] at batch ⊢
      simp [batch]

private theorem execute_schedule_from {machine : Machine α} (reads : List (ReadObservation α))
    (entries : List Entry) (offset : Nat) (state : α)
    (agrees : ∀ read ∈ reads, offset < read.index → read.index ≤ offset + entries.length →
      read.value = (entries.take (read.index - offset)).foldl machine.apply state) :
    machine.executeAll state ((scheduleFrom reads offset entries).map Scheduled.call) =
      (entries.foldl machine.apply state, (scheduleFrom reads offset entries).map Scheduled.answer) := by
  induction entries generalizing offset state with
  | nil => rfl
  | cons entry rest ih =>
    have current : ∀ read ∈ reads, read.index = offset + 1 → read.value = machine.apply state entry := by
      intro read member same
      have value := agrees read member (by omega) (by simp; omega)
      rwa [same, show offset + 1 - offset = 1 by omega] at value
    have later := ih (offset + 1) (machine.apply state entry) (by
      intro read member past covered
      have value := agrees read member (by omega) (by simp; omega)
      rw [show read.index - offset = read.index - (offset + 1) + 1 by omega] at value
      exact value)
    rw [scheduleFrom, List.map_append, Machine.execute_append, execute_at_index reads entry (offset + 1) state current]
    simp only [later, List.foldl_cons, List.map_append]

/-- A single sequential run gives the answers in the schedule and the
same final value as applying the committed log. -/
theorem Reached.execute_schedule {voters} {machine : Machine α} {state} (reached : Reached voters machine state) :
    machine.executeAll machine.initial (state.schedule.map Scheduled.call) =
      ((committedEntries state.app.cluster.commits).foldl machine.apply machine.initial,
        state.schedule.map Scheduled.answer) := by
  unfold State.schedule
  apply execute_schedule_from
  intro read member _ _
  obtain ⟨reply, recorded, observed⟩ := List.mem_filterMap.mp member
  obtain ⟨operation, completed⟩ := reached.completed_replies recorded
  have agrees := completed.2.1
  cases result : reply.result with
  | written => simp [Reply.observation, result] at observed
  | value value =>
    simp [Reply.observation, result] at observed
    subst read
    cases operation with
    | write command =>
      have written := agrees.1
      rw [result] at written
      cases written
    | read =>
      change reply.result = .value _ at agrees
      rw [result] at agrees
      exact Result.value.inj agrees

end QuorumKit.ClusterHistory.Client
