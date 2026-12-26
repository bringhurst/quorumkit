import QuorumKit.Paxos.Acceptor

/-!
# Can a slow reply hide an earlier vote?

B accepts Steve at ballot 3 and promises ballot 8. The network delivers
the promise first. We need a fact about the order of B's disk writes,
regardless of the order in which its replies arrive.

Keep a proof record of each successful write. A crash can lose a reply.
The next step still starts with the last saved image. Failed requests and
restarts leave that image alone. See *Paxos Made Simple*, §§2.2 and 2.5.
-/

namespace QuorumKit.Paxos.History

variable {α : Type}

/-- Only `disk` is available to the acceptor. A promise records the image
from which the peer answered the prepare for every slot. -/
structure Local (α : Type) where
  disk : Acceptor α := {}
  promises : List (Ballot × Acceptor α) := []
  votes : List (Slot × Vote α) := []

inductive Recorded [DecidableEq α] : Local α → Prop where
  | empty : Recorded {}
  | prepare {before : Local α} {after : Acceptor α} {b : Ballot} (prior : Recorded before)
      (saved : before.disk.prepare b = some after) :
      Recorded { before with disk := after, promises := (b, before.disk) :: before.promises }
  | accept {before : Local α} {after : Acceptor α} {slot : Slot} {vote : Vote α}
      (prior : Recorded before) (saved : before.disk.accept slot vote = some after) :
      Recorded { before with disk := after, votes := (slot, vote) :: before.votes }

/-- At one slot, the disk remembers a vote at least as recent as any
vote the peer sent. An empty slot has never received a vote. -/
private structure Sound (localLog : Local α) : Prop where
  latest : ∀ s v, localLog.disk.accepted s = some v →
    (s, v) ∈ localLog.votes ∧ v.ballot ≤ localLog.disk.promised
  covers : ∀ s v, (s, v) ∈ localLog.votes →
    ∃ w, localLog.disk.accepted s = some w ∧ v.ballot ≤ w.ballot

theorem promise_keeps_vote {disk next : Acceptor α} {b : Ballot}
    (saved : disk.prepare b = some next) :
    disk.promised < b ∧ next = { disk with promised := b } := by
  simpa [Acceptor.prepare, eq_comm] using saved

variable [DecidableEq α] {log : Local α}

private theorem accept_keeps_floor {disk next : Acceptor α} {slot : Slot} {v : Vote α}
    (saved : disk.accept slot v = some next) :
    disk.promised ≤ v.ballot ∧ next =
      ⟨v.ballot, fun i => if i = slot then some v else disk.accepted i⟩ := by
  simp [Acceptor.accept, canAccept] at saved
  exact ⟨saved.1.1.2, saved.2.symm⟩

private theorem Recorded.sound (run : Recorded log) : Sound log := by
  induction run with
  | empty => constructor <;> simp
  | prepare prior saved ih =>
    obtain ⟨higher, rfl⟩ := promise_keeps_vote saved
    refine ⟨?_, ih.covers⟩
    intro s v found
    obtain ⟨sent, earlier⟩ := ih.latest s v found
    exact ⟨sent, UInt64.le_trans earlier (UInt64.le_of_lt higher)⟩
  | @accept before after slot vote prior saved ih =>
    obtain ⟨higher, rfl⟩ := accept_keeps_floor saved
    constructor
    · intro s v found
      by_cases same : s = slot
      · simp [same] at found
        subst v
        simp [same]
      · simp [same] at found
        obtain ⟨sent, earlier⟩ := ih.latest s v found
        exact ⟨List.mem_cons_of_mem _ sent, UInt64.le_trans earlier higher⟩
    · intro s v sent
      rcases List.mem_cons.mp sent with head | tail
      · obtain ⟨rfl, rfl⟩ := Prod.mk.inj head
        exact ⟨v, by simp, UInt64.le_refl _⟩
      obtain ⟨w, latest, earlier⟩ := ih.covers s v tail
      by_cases same : s = slot
      · -- A replacement can only raise this slot's ballot.
        have limit := (ih.latest s w latest).2
        exact ⟨vote, by simp [same], UInt64.le_trans earlier (UInt64.le_trans limit higher)⟩
      · exact ⟨w, by simpa [same] using latest, earlier⟩

/-- B saved Steve and lost its reply. If the accept rule still allows
that ballot in this slot, the earlier save covers the new reply. -/
theorem Recorded.repeat_vote (run : Recorded log) {s : Slot} {old vote : Vote α}
    {next : Acceptor α} (found : log.disk.accepted s = some old)
    (same : old.ballot = vote.ballot) (allowed : log.disk.accept s vote = some next) :
    next = log.disk ∧ (s, vote) ∈ log.votes := by
  obtain ⟨saved, floor⟩ := run.sound.latest _ _ found
  obtain ⟨upper, image⟩ := accept_keeps_floor allowed
  have equal : old = vote := by
    simp [Acceptor.accept, canAccept, found, same] at allowed
    exact allowed.1.2
  subst old

  refine ⟨?_, saved⟩
  rw [image, UInt64.le_antisymm floor upper]
  have unchanged : (fun i => if i = s then some vote else log.disk.accepted i) =
      log.disk.accepted := by
    funext i
    split
    · subst i
      exact found.symm
    · rfl
  rw [unchanged]

/-- A leader starts a read in an unused slot. A restart cannot make an
old vote in that slot disappear from its disk. -/
theorem Recorded.unused (run : Recorded log) {s : Slot} (empty : log.disk.accepted s = none)
    (v : Vote α) : (s, v) ∉ log.votes := by
  intro voted
  obtain ⟨_, found, _⟩ := run.sound.covers s v voted
  rw [empty] at found
  contradiction

/-- Can a restarted owner issue a different command in its old ballot?
The owner saves its own vote first. If the disk has moved on, the old
ballot fails the promise check. Otherwise the retry must match the vote. -/
theorem Recorded.one_vote (run : Recorded log) {s : Slot} {p q : Vote α}
    (first : (s, p) ∈ log.votes) (second : (s, q) ∈ log.votes)
    (same : p.ballot = q.ballot) : p = q := by
  induction run generalizing p q with
  | empty => contradiction
  | prepare _ _ ih => exact ih first second same
  | @accept before after slot vote prior saved ih =>
    by_cases here : s = slot
    · subst slot
      have retry : ∀ v, (s, v) ∈ before.votes → v.ballot = vote.ballot → v = vote := by
        intro v sent equal
        obtain ⟨latest, found, lower⟩ := prior.sound.covers s v sent
        obtain ⟨recorded, upper⟩ := prior.sound.latest s latest found
        have floor := (accept_keeps_floor saved).1
        have matchBallot : latest.ballot = vote.ballot :=
          UInt64.le_antisymm (UInt64.le_trans upper floor) (equal ▸ lower)
        have previous := ih sent recorded (equal.trans matchBallot.symm)
        have copy : latest = vote := by
          simp [Acceptor.accept, canAccept, found, matchBallot] at saved
          exact saved.1.2
        exact previous.trans copy

      simp only [List.mem_cons, Prod.mk.injEq, true_and] at first second
      rcases first with rfl | old <;> rcases second with rfl | other
      · rfl
      · exact (retry _ other same.symm).symm
      · exact retry _ old same
      · exact ih old other same
    · exact ih (by simpa [here] using first) (by simpa [here] using second) same

/-- If B once replied to an accept, its current vote covers that ballot.
At the same ballot the saved entry must still be the one B signed off on. -/
theorem Recorded.covered (run : Recorded log) {s : Slot} {v : Vote α}
    (sent : (s, v) ∈ log.votes) :
    ∃ w, log.disk.accepted s = some w ∧ v.ballot ≤ w.ballot ∧
      w.ballot ≤ log.disk.promised ∧ (v.ballot = w.ballot → v = w) := by
  obtain ⟨w, found, lower⟩ := run.sound.covers s v sent
  obtain ⟨saved, upper⟩ := run.sound.latest s w found
  exact ⟨w, found, lower, upper, run.one_vote sent saved⟩

/-- Zero marks an empty slot at the C boundary. No saved vote can use it. -/
theorem Recorded.nonzero (run : Recorded log) {s : Slot} {v : Vote α}
    (sent : (s, v) ∈ log.votes) : v.ballot ≠ 0 := by
  induction run with
  | empty => contradiction
  | prepare _ _ ih => exact ih sent
  | accept _ saved ih =>
    rcases List.mem_cons.mp sent with head | old
    · obtain ⟨rfl, rfl⟩ := Prod.mk.inj head
      simp [Acceptor.accept, canAccept] at saved
      exact saved.1.1.1
    · exact ih old

/-- A promise reports a real, lower vote whenever the slot is occupied.
Every lower vote in the entire history was already covered at that cut. -/
structure Report (log : Local α) (b : Ballot) (image : Acceptor α) : Prop where
  floor : b ≤ log.disk.promised
  origin : ∀ s v, image.accepted s = some v → (s, v) ∈ log.votes ∧ v.ballot < b
  covers : ∀ s v, (s, v) ∈ log.votes → v.ballot < b →
    ∃ w, image.accepted s = some w ∧ v.ballot ≤ w.ballot

theorem Recorded.report (run : Recorded log) {b : Ballot} {image : Acceptor α}
    (sent : (b, image) ∈ log.promises) : Report log b image := by
  induction run with
  | empty => simp at sent
  | prepare prior saved ih =>
    obtain ⟨higher, rfl⟩ := promise_keeps_vote saved
    rcases List.mem_cons.mp sent with head | tail
    · obtain ⟨rfl, rfl⟩ := Prod.mk.inj head
      refine ⟨UInt64.le_refl _, ?_, fun s v h _ => prior.sound.covers s v h⟩
      intro s v found
      obtain ⟨vote, earlier⟩ := prior.sound.latest s v found
      exact ⟨vote, UInt64.lt_of_le_of_lt earlier higher⟩
    · have old := ih tail
      exact ⟨UInt64.le_trans old.floor (UInt64.le_of_lt higher), old.origin, old.covers⟩
  | accept prior saved ih =>
    obtain ⟨higher, rfl⟩ := accept_keeps_floor saved
    have old := ih sent
    have floor := UInt64.le_trans old.floor higher
    refine ⟨floor, ?_, ?_⟩
    · intro s v found
      obtain ⟨vote, earlier⟩ := old.origin s v found
      exact ⟨List.mem_cons_of_mem _ vote, earlier⟩
    · intro s v voted lower
      rcases List.mem_cons.mp voted with head | tail
      · -- The promise blocks this late accept, even if its request was already in flight.
        have same := (Prod.mk.inj head).2
        exact (UInt64.not_lt.mpr floor (same ▸ lower)).elim
      · exact old.covers s v tail lower

end QuorumKit.Paxos.History
