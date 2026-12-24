import QuorumKit.Raft.History.Client.SequentialClient

/-!
# Replay one sequence of client calls

Visit committed indexes in order. Put the write at that index first.
Then put all the reads that observed that index. A barrier does not
change the value. A pending write is included if its entry committed.
Reads within one index yield the same state. Order them by invocation
so a later call can observe the same index as an earlier reply.
-/

namespace QuorumKit.Raft.History.Client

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

private def insertRead (read : ReadObservation α) : List (ReadObservation α) → List (ReadObservation α)
  | [] => [read]
  | head :: tail => if read.id ≤ head.id then read :: head :: tail else head :: insertRead read tail

private def orderReads : List (ReadObservation α) → List (ReadObservation α)
  | [] => []
  | read :: tail => insertRead read (orderReads tail)

private theorem insertRead_perm (read : ReadObservation α) (reads : List (ReadObservation α)) :
    List.Perm (insertRead read reads) (read :: reads) := by
  -- Moving a read earlier in a batch must preserve the other reads. A permutation lets us
  -- account for every occurrence.
  induction reads with
  | nil => exact .refl _
  | cons head tail ih =>
    unfold insertRead
    split
    · exact .refl _
    · exact (ih.cons head).trans (.swap read head tail)

private theorem orderReads_perm (reads : List (ReadObservation α)) : List.Perm (orderReads reads) reads := by
  induction reads with
  | nil => exact .nil
  | cons read tail ih => exact (insertRead_perm read (orderReads tail)).trans (ih.cons read)

private def readBatch (reads : List (ReadObservation α)) (index : Nat) : List (ReadObservation α) :=
  orderReads (reads.filter fun read => read.index == index)

@[simp] private theorem mem_readBatch {reads index} {read : ReadObservation α} :
    read ∈ readBatch reads index ↔ read ∈ reads ∧ read.index = index := by
  rw [readBatch, (orderReads_perm _).mem_iff]
  simp

private def readsAt (reads : List (ReadObservation α)) (index : Nat) : List (Scheduled α) :=
  (readBatch reads index).map .read

/-- At an equal index, put the write first and order reads by request ID. -/
def Scheduled.sameIndexOrder : Scheduled α → Scheduled α → Prop
  | .write .., .read _ => True
  | .read first, .read second => first.id ≤ second.id
  | _, _ => False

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
    exact (mem_readBatch.mp selected).2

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

private theorem insertRead_ordered (read : ReadObservation α) {reads : List (ReadObservation α)}
    (ordered : reads.Pairwise (fun a b => a.id ≤ b.id)) :
    (insertRead read reads).Pairwise (fun a b => a.id ≤ b.id) := by
  induction ordered with
  | nil => exact List.pairwise_singleton _ _
  | @cons head tail head_le tailOrder ih =>
    unfold insertRead
    split
    · rename_i earlier
      refine .cons (fun next member => ?_) (.cons head_le tailOrder)
      rcases List.mem_cons.mp member with rfl | other
      · exact earlier
      · exact Nat.le_trans earlier (head_le _ other)
    · rename_i later
      refine .cons (fun next member => ?_) ih
      rcases List.mem_cons.mp ((insertRead_perm _ _).mem_iff.mp member) with rfl | other
      · exact Nat.le_of_not_ge later
      · exact head_le _ other

private theorem orderReads_ordered (reads : List (ReadObservation α)) :
    (orderReads reads).Pairwise (fun a b => a.id ≤ b.id) := by
  induction reads with
  | nil => exact .nil
  | cons read tail ih => exact insertRead_ordered read ih

private theorem sameIndexBatch_ordered (reads : List (ReadObservation α)) (entry : Entry) (index : Nat) :
    (writeAt entry index ++ readsAt reads index).Pairwise Scheduled.sameIndexOrder := by
  have sorted : (readsAt reads index).Pairwise Scheduled.sameIndexOrder :=
    List.pairwise_map.mpr (orderReads_ordered _)
  unfold writeAt
  cases entry.command with
  | zero => exact sorted
  | succ command =>
    refine .cons ?_ sorted
    intro event member
    obtain ⟨_, _, rfl⟩ := List.mem_map.mp member
    trivial

/-- The sequential run visits indexes in order and keeps ties in their
order within one index. -/
theorem schedule_ordered_with_ties (reads : List (ReadObservation α)) (offset : Nat) (entries : List Entry) :
    (scheduleFrom reads offset entries).Pairwise (fun a b => a.index < b.index ∨
      a.index = b.index ∧ a.sameIndexOrder b) := by
  induction entries generalizing offset with
  | nil => exact .nil
  | cons entry rest ih =>
    rw [scheduleFrom, List.pairwise_append]
    refine ⟨(sameIndexBatch_ordered reads entry (offset + 1)).imp_of_mem ?_, ih (offset + 1), ?_⟩
    · intro left right inLeft inRight order
      exact Or.inr ⟨(batch_index inLeft).trans (batch_index inRight).symm, order⟩
    · intro left inLeft right inRight
      rw [batch_index inLeft]
      exact Or.inl (schedule_index_range inRight).1

theorem schedule_ordered (reads : List (ReadObservation α)) (offset : Nat) (entries : List Entry) :
    (scheduleFrom reads offset entries).Pairwise (fun earlier later => earlier.index ≤ later.index) :=
  (schedule_ordered_with_ties reads offset entries).imp fun order =>
    order.elim Nat.le_of_lt (fun tied => Nat.le_of_eq tied.1)

theorem schedule_nodup {reads : List (ReadObservation α)} (distinct : reads.Nodup)
    (offset : Nat) (entries : List Entry) : (scheduleFrom reads offset entries).Nodup := by
  induction entries generalizing offset with
  | nil => exact List.nodup_nil
  | cons entry rest ih =>
    rw [scheduleFrom, List.nodup_append]
    refine ⟨?_, ih (offset + 1), ?_⟩
    · have observations : (readsAt reads (offset + 1)).Nodup := by
        have batch : (readBatch reads (offset + 1)).Nodup :=
          (orderReads_perm _).nodup_iff.mpr (distinct.filter _)
        exact batch.map _ (fun _ _ different same => different (Scheduled.read.inj same))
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
  have executeReadBatch : ∀ batch : List (ReadObservation α),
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

  -- All the reads in this batch observe the same prefix. Execute the entire batch before
  -- moving on to the next entry.
  have batch := executeReadBatch (readBatch reads index) (by
    intro read member
    obtain ⟨inReads, sameIndex⟩ := mem_readBatch.mp member
    exact agrees read inReads sameIndex)
  cases entry with
  | mk term command =>
    cases command with
    | zero =>
      simpa [writeAt, readsAt, Scheduled.call, Scheduled.answer, List.map_map, Function.comp_def, Machine.apply] using batch
    | succ command =>
      simp [writeAt, readsAt, Scheduled.call, Scheduled.answer, List.map_map, Function.comp_def,
        Machine.executeAll, Machine.execute, Machine.apply] at batch ⊢
      simp [batch]

/-- Replay observations that agree with their prefixes. The offset and
initial state describe the prefix before this slice. -/
theorem execute_schedule_from {machine : Machine α} (reads : List (ReadObservation α))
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

end QuorumKit.Raft.History.Client
