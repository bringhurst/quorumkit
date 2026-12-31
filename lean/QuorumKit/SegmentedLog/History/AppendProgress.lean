import QuorumKit.SegmentedLog.AppendWait
import QuorumKit.SegmentedLog.History.Journal

/-!
# When can the leader save an append result?

Fix one issued batch after the last leader change. Wait for one covering
ACK per disk, then for the partition group to schedule application. No
common delivery deadline is needed. A separate timer limits how long the
producer waits, even if one disk never sends an ACK.
-/

namespace QuorumKit.SegmentedLog.History

variable {Value : Type} {segment : Segment} {state : Nat → Writer segment (AppendRecord Value)}
  {event : Nat → Option Ack} {index : Nat}

/-- A missing packet, a retry timer or a disk still doing I/O can leave
the inbox empty. A delivered ACK must pass the ordinary writer checks. -/
def Receives (state : Nat → Writer segment (AppendRecord Value)) (event : Nat → Option Ack) : Prop :=
  ∀ t, state (t + 1) = match event t with
    | none => state t
    | some ack => (state t).hear ack

namespace Receives

theorem same (run : Receives state event) (t : Nat) : (state t).issued = (state 0).issued := by
  induction t with
  | zero => rfl
  | succ t prior =>
    rw [run t]
    cases event t with
    | none => exact prior
    | some ack =>
      simp only [Writer.hear]
      split <;> exact prior

private theorem monotone (run : Receives state event) (peer t : Nat) :
    (state t).counts peer ≤ (state (t + 1)).counts peer := by
  rw [run t]
  cases event t with
  | none => exact Nat.le_refl _
  | some ack =>
    simp only [Writer.hear]
    split
    · rename_i checked
      dsimp only
      split
      · subst peer
        exact Nat.le_of_lt checked.2.2.2
      · exact Nat.le_refl _
    · exact Nat.le_refl _

/-- A useful ACK can arrive before or after a longer ACK. In either case
all later counts for that replica cover the frame. -/
private theorem covered (run : Receives state event) {peer t count : Nat} (member : peer ∈ segment.copies)
    (packet : event t = some ⟨segment, peer, count⟩) (fits : count ≤ (state 0).issued.length) :
    ∀ k ≥ t + 1, count ≤ (state k).counts peer := by
  have first : count ≤ (state (t + 1)).counts peer := by
    rw [run t, packet]
    simp [Writer.hear, member, run.same, fits]
    split <;> (try simp) <;> omega

  intro k later
  obtain ⟨delay, rfl⟩ := Nat.exists_eq_add_of_le later
  clear later
  induction delay with
  | zero => exact first
  | succ delay prior => exact Nat.le_trans prior (run.monotone peer _)

/-- For each disk the host retries the frame until it has flushed through
`index` and delivered a covering ACK. The last of finitely many delivery
times is a witness that every later writer state covers this frame. -/
theorem all_saved (run : Receives state event) (valid : segment.valid)
    (issued : index < (state 0).issued.length)
    (delivery : ∀ peer ∈ segment.copies, ∃ t count, event t = some ⟨segment, peer, count⟩ ∧
      index < count ∧ count ≤ (state 0).issued.length) :
    ∃ start, ∀ k ≥ start, index < (state k).committed := by
  have gathered (peers : List Nat) (subset : peers ⊆ segment.copies) :
      ∃ start, ∀ k ≥ start, ∀ peer ∈ peers, index < (state k).counts peer := by
    induction peers with
    | nil => exact ⟨0, by simp⟩
    | cons peer rest ih =>
      have member := subset List.mem_cons_self
      obtain ⟨t, count, packet, enough, fits⟩ := delivery peer member
      obtain ⟨start, done⟩ := ih (fun _ h => subset (List.mem_cons_of_mem _ h))
      refine ⟨max (t + 1) start, fun k later other belongs => ?_⟩
      rcases List.mem_cons.mp belongs with rfl | inTail
      · exact Nat.lt_of_lt_of_le enough (run.covered member packet fits k (by omega))
      · exact done k (by omega) other inTail

  obtain ⟨start, covered⟩ := gathered segment.copies (fun _ h => h)
  refine ⟨start, fun k later => (committed_iff valid (index + 1)).mpr ⟨?_, covered k later⟩⟩
  rw [run.same]
  exact issued

/-- Apply the next item in a stable assignment. Earlier records must
already be in the journal. The quorum must continue to run the apply
worker, and the host must save its output before releasing a reply. -/
theorem applies (run : Receives state event) {book : Journal Value} {item : AppendRecord Value}
    (valid : segment.valid) (active : segment = book.active) (origin : segment.lineage = book.first.lineage)
    (issued : (state 0).issued[index]? = some item) (position : item.position = segment.address index)
    (next : item.position.offset = book.results.length) (fresh : record book.results item = some (item :: book.results))
    (delivery : ∀ peer ∈ segment.copies, ∃ t count, event t = some ⟨segment, peer, count⟩ ∧
      index < count ∧ count ≤ (state 0).issued.length)
    (scheduled : Nat → Prop) (fair : ∀ t, ∃ k ≥ t, scheduled k) :
    ∃ k, scheduled k ∧ book.commit (state k) index = some ({ book with results := item :: book.results }, item) := by
  obtain ⟨start, ready⟩ := run.all_saved valid (List.getElem?_eq_some_iff.mp issued).choose delivery
  obtain ⟨k, later, work⟩ := fair start
  refine ⟨k, work, ?_⟩
  simp [Journal.commit, Journal.applyFrame, guard, origin, ← active, ready k later, run.same, issued,
    ← position, next, fresh]

end Receives

variable [DecidableEq Value] {key : Nat} {payload : Value} {wait : Nat → AppendWait}
  {input : Nat → AppendWait.Event Value}

/-- A delivered result from any later image still completes a waiting
call at the same address. This includes a retry after expiration. -/
theorem answered {before saved image : Journal Value} {item : AppendRecord Value}
    {writer : Writer segment (AppendRecord Value)} (commit : before.commit writer index = some (saved, item))
    (later : Continues saved image) :
    AppendWait.step item.request item.value .admitted (.result image) = .done (.applied item.position) := by
  have found := (later.preserves (committed_frame commit)).2.2.2 item.value
  simp [AppendWait.step, found]

/-- The first answer wins, including a timeout that raced application. -/
theorem final_answer (answer : Answer) (event : AppendWait.Event Value) :
    AppendWait.step key payload (.done answer) event = .done answer := by
  cases event <;> rfl

private theorem stays_done {t : Nat} {answer : Answer}
    (run : ∀ k, wait (k + 1) = AppendWait.step key payload (wait k) (input k))
    (finished : wait t = .done answer) : ∀ k ≥ t, wait k = .done answer := by
  intro k later
  obtain ⟨delay, rfl⟩ := Nat.exists_eq_add_of_le later
  clear later
  induction delay with
  | zero => exact finished
  | succ delay prior => rw [← Nat.add_assoc, run, prior, final_answer]

/-- Start the clock at admission. The writer can finish saving the frame
at any time. Until the first reply or stop reaches Alice, her retries
can see the old journal. Check both orders of that race, including when
the first reply comes from a later journal after a roll or restart. -/
theorem first_answer {before saved image : Journal Value} {item : AppendRecord Value} {t : Nat}
    {writer : Writer segment (AppendRecord Value)} (commit : before.commit writer index = some (saved, item))
    (later : Continues saved image) (start : wait 0 = .admitted)
    (run : ∀ k, wait (k + 1) = AppendWait.step item.request item.value (wait k) (input k))
    (earlier : ∀ k < t, input k = .idle ∨ input k = .result before)
    (first : input t = .stop ∨ input t = .result image) :
    (input t = .stop ∧ ∀ k > t, wait k = .done .unknown) ∨
    (input t = .result image ∧ ∀ k > t, wait k = .done (.applied item.position)) := by
  -- A successful commit used a fresh request ID. No lookup in the old
  -- journal could have given Alice a position before this reply.
  have fresh := (recorded (committed_frame commit).saved).2
  have missing : before.results.find? (·.request == item.request) = none := by
    simp [List.find?_eq_none]
    exact fun row member => (fresh row member).1
  have waiting (k : Nat) (within : k ≤ t) : wait k = .admitted := by
    induction k with
    | zero => exact start
    | succ k ih =>
      rw [run, ih (by omega)]
      rcases earlier k within with idle | previous
      · rw [idle, AppendWait.step]
      · simp [previous, AppendWait.step, retry, missing]

  rcases first with stop | reply
  · left
    refine ⟨stop, stays_done (t := t + 1) run ?_⟩
    rw [run, waiting t (Nat.le_refl _), stop, AppendWait.step]
  · right
    refine ⟨reply, stays_done (t := t + 1) run ?_⟩
    rw [run, waiting t (Nat.le_refl _), reply, answered commit later]

/-- Once the host admits a frame, a failed disk or lost reply leaves
an unknown outcome. A caller that times out in the queue gets a refusal. -/
theorem deadline (run : ∀ t, wait (t + 1) = AppendWait.step key payload (wait t) (input t))
    (timer : ∃ t, input t = .stop) : ∃ t answer, ∀ k ≥ t, wait k = .done answer := by
  obtain ⟨t, stop⟩ := timer
  have finished : ∃ answer, wait (t + 1) = .done answer := by
    rw [run t, stop]
    cases wait t <;> exact ⟨_, rfl⟩

  obtain ⟨answer, done⟩ := finished
  exact ⟨t + 1, answer, stays_done run done⟩

end QuorumKit.SegmentedLog.History
