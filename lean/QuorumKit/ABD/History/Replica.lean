import QuorumKit.ABD.Replica
import QuorumKit.ABD.History.Read

/-!
# What survives the trip home?

Bob has a receipt for Steve and a disk that says Shirley. Look at the
acknowledgments for the receipt and the last published generation for
the next boot. Only one of those records has to name Steve.
-/

namespace QuorumKit.ABD.History

variable {α : Type} {site : Site} {disk : Disk α} {r : Replica α} {step : Step α}

/-- Even with concurrent writers, the disk covers the whole reserved
tag. The writer number breaks a tie on the counter. -/
theorem recovered_floor {boot : Replica α} (opened : Replica.reopen site disk = some boot) :
    boot = { site, disk } ∧ disk.floor site.peer ≤ disk.cell.tag ∧
    (disk.cell.tag.writer = site.peer → disk.cell.tag.counter ≤ disk.reserved) := by
  unfold Replica.reopen at opened
  split at opened
  · rename_i valid
    cases opened
    simp only [Disk.valid, Disk.remembers, Bool.and_eq_true_iff, decide_eq_true_eq] at valid
    exact ⟨rfl, valid.1.2.2.2.2, valid.1.1.2⟩
  · contradiction

/-- Both phases retry only to peers that have yet to answer. -/
theorem retry_query {write : Option α} {answers : List (Report α)}
    (phase : r.pending = .query write answers) {peers message}
    (sent : r.retry.send = some ⟨peers, message⟩) :
    r.retry.next = r ∧ message = .query r.id ∧
      ∀ p, p ∈ peers ↔ p ∈ r.site.group.peers ∧ ∀ a ∈ answers, a.peer ≠ p := by
  simp [Replica.retry, phase] at sent
  obtain ⟨rfl, rfl⟩ := sent
  simp [Replica.retry, phase]

theorem retry_copy {writing : Bool} {cell : Cell α} {acks : List Ack}
    (phase : r.pending = .copy writing cell acks) {peers message}
    (sent : r.retry.send = some ⟨peers, message⟩) :
    r.retry.next = r ∧ message = .copy r.id cell ∧
      ∀ p, p ∈ peers ↔ p ∈ r.site.group.peers ∧ ∀ a ∈ acks, a.peer ≠ p := by
  simp [Replica.retry, phase] at sent
  obtain ⟨rfl, rfl⟩ := sent
  simp [Replica.retry, phase]

/-- A receipt consumes the call. Further replies find an idle peer.
The same acknowledgments give the first premise of `read_after`. -/
theorem receipt {writing : Bool} {cell : Cell α} {acks : List Ack} {result : Completion α}
    (done : (r.count writing cell acks).completed = some result) :
    acknowledged r.site.group r.id cell.tag acks = true ∧
      (r.count writing cell acks).next.pending = .idle ∧
      result = (if writing then .written r.id cell.tag else .read r.id cell) := by
  unfold Replica.count at done ⊢
  split at done
  · rename_i complete
    simp [complete, ← Option.some.inj done]
  · contradiction

variable [DecidableEq α]

/-- Local and remote copies both raise the server's durable floor.
A stale copy can also leave the server alone. -/
theorem put_covers {peer : Nat} {cell : Cell α} {saved : Disk α}
    (stored : disk.put peer cell = .ok saved) :
    disk.cell.tag ≤ saved.cell.tag ∧ cell.tag ≤ saved.cell.tag ∧
      (saved.cell = disk.cell ∨ saved.cell = cell) ∧ saved.reserved = disk.reserved ∧
      saved.sequence = disk.sequence := by
  unfold Disk.put at stored
  split at stored
  · contradiction
  split at stored
  · rename_i _ copied
    cases stored
    have facts := Cell.installed copied
    exact ⟨facts.2.1, facts.2.2, facts.1, rfl, rfl⟩
  · contradiction

/-- A generation number can stand in for the entire save decision.
The host may skip a write only when it would write the same disk. -/
theorem published {after saved : Disk α} (ok : disk.publish after = .ok saved) :
    (saved = disk ∧ after = disk) ∨
    (saved = { after with generation := disk.generation + 1 } ∧ saved.generation < 2^63) := by
  unfold Disk.publish at ok
  split at ok
  · cases ok
    exact Or.inl ⟨rfl, by assumption⟩
  split at ok
  · cases ok
    exact Or.inr ⟨rfl, by assumption⟩
  · contradiction

/-- Save the staged generation before any message or result escapes.
Reopening that generation loses only the pending call. -/
theorem restart {draft : Step α} (ok : r.stage draft = .ok step) :
    Replica.reopen r.site step.next.disk = some { site := r.site, disk := step.next.disk } ∧
    (step.next.disk.generation = r.disk.generation → step.next.disk = r.disk) ∧
    r.disk.publish draft.next.disk = .ok step.next.disk ∧
    step.started = draft.started ∧ step.send = draft.send ∧ step.completed = draft.completed := by
  cases saved : r.disk.publish draft.next.disk with
  | error => simp [Replica.stage, saved, bind, Except.bind] at ok
  | ok disk =>
    cases valid : disk.valid r.site with
    | false => simp [Replica.stage, saved, valid, bind, Except.bind, throw] at ok
    | true =>
      simp [Replica.stage, saved, valid, bind, Except.bind, pure, Except.pure] at ok
      subst step
      refine ⟨by simp [Replica.reopen, valid], ?_, rfl, rfl, rfl, rfl⟩
      intro same
      rcases published saved with ⟨unchanged, _⟩ | ⟨fresh, _⟩
      · exact unchanged
      · change disk.generation = r.disk.generation at same
        rw [fresh] at same
        exact False.elim (Nat.succ_ne_self _ same)

/-- The local acknowledgment is about the pair that goes to disk. In
particular a racing writer can raise the server's tag during the query. -/
theorem local_copy {cell : Cell α} {writing : Bool} (ok : r.copy writing cell = .ok step) :
    cell.tag ≤ step.next.disk.cell.tag ∧ r.disk.cell.tag ≤ step.next.disk.cell.tag ∧
    step.next.disk.reserved = (if writing then cell.tag.counter else r.disk.reserved) ∧
    step.next.disk.sequence = r.disk.sequence ∧ step.send = step.next.retry.send := by
  unfold Replica.copy at ok
  simp only [bind, Except.bind] at ok
  split at ok
  · contradiction
  split at ok
  · contradiction
  · rename_i _ saved
    obtain ⟨old, incoming, _, counter, sequence⟩ := put_covers saved
    cases ok
    unfold Replica.count
    split <;> exact ⟨incoming, old, counter, sequence, rfl⟩

/-- A read that starts copying has chosen a real reply with a tag at
least as high as every member of this query quorum. -/
theorem read_copies {answers : List (Report α)} {cell : Cell α} {acks : List Ack}
    (ok : r.collect none answers = .ok step) (phase : step.next.pending = .copy false cell acks) :
    ∃ best ∈ answers, best.cell = cell ∧ r.site.group.enough r.site.group.queries (answers.map (·.peer)) ∧
      ∀ a ∈ answers, a.request = r.id ∧ a.cell.tag ≤ cell.tag := by
  cases chosen : select r.site.group r.id answers with
  | none =>
    simp [Replica.collect, chosen] at ok
    subst step
    contradiction
  | some best =>
    obtain ⟨quorum, member, greatest⟩ := selected chosen
    simp [Replica.collect, chosen] at ok
    unfold Replica.copy at ok
    simp only [bind, Except.bind] at ok
    split at ok
    · contradiction
    split at ok
    · contradiction
    · cases ok
      unfold Replica.count at phase
      split at phase
      · contradiction
      · cases phase
        exact ⟨best, member, rfl, quorum, greatest⟩

/-- After the query a writer saves its new reservation even if a
competing copy already put a higher tag on the local server. -/
theorem reserve_multi {value : α} {answers : List (Report α)} {cell : Cell α}
    (chosen : multiWrite r.site.group r.id r.disk.reserved value answers = some cell)
    (ok : r.collect (some value) answers = .ok step) :
    step.next.disk.reserved = cell.tag.counter ∧ cell.tag ≤ step.next.disk.cell.tag ∧
      r.disk.reserved < cell.tag.counter ∧ cell.tag.writer = r.site.peer ∧
      ∀ a ∈ answers, a.cell.tag < cell.tag := by
  simp [Replica.collect, chosen] at ok
  obtain ⟨localTag, _, reservation, _⟩ := local_copy ok
  unfold multiWrite at chosen
  split at chosen
  · obtain ⟨best, found, rfl⟩ := Option.map_eq_some_iff.mp chosen
    refine ⟨reservation, localTag, ?_, rfl, ?_⟩
    · simp only [Tag.next]
      omega
    · intro a member
      have prior := ((selected found).2.2 a member).2
      simp only [Tag.le_iff] at prior
      simp only [Tag.next, Tag.lt_iff]
      omega
  · contradiction

private theorem query_sequence {write : Option α} {answers : List (Report α)}
    (ok : r.collect write answers = .ok step) : step.next.disk.sequence = r.disk.sequence := by
  cases write <;> simp only [Replica.collect] at ok <;> split at ok
  · exact (local_copy ok).2.2.2.1
  · cases ok
    rfl
  · exact (local_copy ok).2.2.2.1
  · cases ok
    rfl

private theorem first_sequence {write : Option α} (ok : r.firstTrip write = .ok step) :
    step.next.disk.sequence = r.disk.sequence := by
  unfold Replica.firstTrip at ok
  split at ok
  · split at ok
    · exact (local_copy ok).2.2.2.1
    · contradiction
  · simp only [bind, Except.bind] at ok
    split at ok
    · contradiction
    split at ok
    · contradiction
    · rename_i _ query
      have same := query_sequence query
      cases ok
      exact same

/-- Before the first query, copy or one-door answer can leave, there
is a fresh request in the very next generation. -/
theorem start_saved {write : Option α} (ok : r.beginCall write = .ok step) :
    r.pending = .idle ∧ step.started = some (reserve r.site.peer r.disk.sequence) ∧
    step.next.disk.sequence = r.disk.sequence + 1 ∧
    step.next.disk.generation = r.disk.generation + 1 ∧ step.next.disk.generation < 2^63 := by
  simp only [Replica.beginCall, bind, Except.bind] at ok
  split at ok
  · contradiction
  · rename_i idle
    split at ok
    · contradiction
    · rename_i draft trip
      obtain ⟨_, _, saved, started, _⟩ := restart ok
      have fresh : draft.next.disk.sequence = r.disk.sequence + 1 := first_sequence trip
      rcases published saved with ⟨_, same⟩ | ⟨image, fits⟩
      · change draft.next.disk = r.disk at same
        rw [same] at fresh
        omega
      · exact ⟨by simpa using idle, started, (congrArg Disk.sequence image).trans fresh,
          congrArg Disk.generation image, fits⟩

/-- A query only inspects the disk. A reply can start a local copy,
and a neighbor can send a copy. Both changes go through `stage`. -/
theorem receive_saved {sender : Nat} {message : Message α}
    (ok : r.receive sender message = .ok step) (changed : step.next.disk ≠ r.disk) :
    step.next.disk.generation = r.disk.generation + 1 ∧ step.next.disk.generation < 2^63 := by
  have saved {draft : Step α} (staged : r.stage draft = .ok step) :
      step.next.disk.generation = r.disk.generation + 1 ∧ step.next.disk.generation < 2^63 := by
    rcases published (restart staged).2.2.1 with ⟨same, _⟩ | ⟨fresh, fits⟩
    · exact False.elim (changed same)
    · exact ⟨congrArg Disk.generation fresh, fits⟩

  simp only [Replica.receive, bind, Except.bind, pure, Except.pure, throw, MonadExcept.throw] at ok
  -- Drop refusals and unchanged disks. Both copy paths end in a staged save.
  repeat' split at ok
  all_goals first | contradiction | exact saved ok | cases ok
  all_goals try exact False.elim (changed rfl)

  -- Counting an acknowledgment changes only the pending call.
  unfold Replica.count at changed
  split at changed <;> exact False.elim (changed rfl)

end QuorumKit.ABD.History
