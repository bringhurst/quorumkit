import QuorumKit.Paxos.History.Fast.Invitation

/-!
# Could the second invitation name someone else?

A sends Steve in a classic round, crashes and tries to send Shirley
in that round. Sending consumed A's chance to issue a name. Preparing
again would need a higher promise. A delayed packet still names Steve.

Follow the same events in a fast round. Now a single invitation can
explain different votes on two disks.
-/

namespace QuorumKit.Paxos.History.Fast

open QuorumKit.Paxos.Fast

variable {α : Type} [DecidableEq α] {q : Quorums} {w : World α} {proposed : α → Prop}

structure Sound (q : Quorums) (proposed : α → Prop) (w : World α) : Prop where
  valid : q.valid = true
  recorded : ∀ peer, Recorded (w.logs peer)
  waiting : ∀ b, w.pending (q.owner b) = some b →
    (∃ image, (b, image) ∈ (w.logs (q.owner b)).promises) ∧ ∀ m, (b, m) ∉ w.sent
  issued : ∀ b m, (b, m) ∈ w.sent → Issued q proposed w b m
  unique : ∀ b x y, (b, x) ∈ w.sent → (b, y) ∈ w.sent → x = y
  backed : ∀ peer v, (1, v) ∈ (w.logs peer).votes → proposed v.value ∧
    ∃ m, (v.ballot, m) ∈ w.sent ∧ m.allows v.value = true

namespace Sound

private theorem promise (s : Sound q proposed w) {p b disk}
    (saved : q.prepare p (q.owner b) b (w.logs p).disk = some disk) :
    Sound q proposed (w.promise q p b disk) := by
  have write : (w.logs p).disk.prepare b = some disk := by
    unfold Quorums.prepare at saved
    split at saved <;> first | assumption | contradiction
  have keep : ∀ peer, (w.logs peer).promises ⊆ ((w.promise q p b disk).logs peer).promises := by
    intro peer
    by_cases same : peer = p <;> simp [World.promise, same]

  refine ⟨s.valid, ?_, ?_, fun i m h => (s.issued i m h).keep keep, s.unique, ?_⟩
  · intro peer
    by_cases same : peer = p
    · subst peer
      simpa [World.promise] using Recorded.prepare (s.recorded p) write
    · simpa [World.promise, same] using s.recorded peer
  · intro i active
    simp only [World.promise, World.wait] at active
    split at active
    · split at active <;> try contradiction
      cases active
      subst p
      refine ⟨⟨(w.logs (q.owner b)).disk, by simp [World.promise]⟩, ?_⟩
      intro m sent
      obtain ⟨image, old⟩ := (s.issued _ m sent).started
      have floor := ((s.recorded _).report old).floor
      exact UInt64.not_lt.mpr floor (promise_keeps_vote write).1
    · obtain ⟨⟨image, old⟩, unused⟩ := s.waiting i active
      exact ⟨⟨image, keep _ old⟩, unused⟩
  · intro peer v vote
    apply s.backed peer v
    by_cases same : peer = p <;> simpa [World.promise, same] using vote

private theorem invite (s : Sound q proposed w) {b replies fresh m}
    (active : w.pending (q.owner b) = some b)
    (genuine : ∀ r ∈ replies, Reported w.logs 1 b r)
    (input : ∀ name, fresh = some name → proposed name)
    (choice : q.invite (q.owner b) b replies fresh = some m) :
    Sound q proposed (w.send (q.owner b) b m) := by
  obtain ⟨started, unused⟩ := s.waiting b active
  refine ⟨s.valid, s.recorded, ?_, ?_, ?_, ?_⟩
  · intro i pending
    simp only [World.send, World.wait] at pending
    split at pending <;> try contradiction
    rename_i other
    obtain ⟨saved, freshRound⟩ := s.waiting i pending
    refine ⟨saved, ?_⟩
    intro msg sent
    rcases List.mem_cons.mp sent with new | old
    · exact other (congrArg q.owner (Prod.mk.inj new).1)
    · exact freshRound msg old
  · intro i msg sent
    rcases List.mem_cons.mp sent with new | old
    · obtain ⟨rfl, rfl⟩ := Prod.mk.inj new
      exact (History.Fast.issued s.recorded (fun p v vote => (s.backed p v vote).1)
        started genuine input choice).keep (fun _ => List.Subset.refl _)
    · exact (s.issued i msg old).keep (fun _ => List.Subset.refl _)
  · intro i x y left right
    rcases List.mem_cons.mp left with new | old <;> rcases List.mem_cons.mp right with other | prior
    · exact (Prod.mk.inj (new.trans other.symm)).2
    · obtain ⟨rfl, _⟩ := Prod.mk.inj new
      exact (unused y prior).elim
    · obtain ⟨rfl, _⟩ := Prod.mk.inj other
      exact (unused x old).elim
    · exact s.unique i x y old prior
  · intro peer v vote
    obtain ⟨proposal, msg, sent, allowed⟩ := s.backed peer v vote
    exact ⟨proposal, msg, List.mem_cons_of_mem _ sent, allowed⟩

private theorem vote (s : Sound q proposed w) {p v m disk}
    (sent : (v.ballot, m) ∈ w.sent) (direct : m = .free → proposed v.value)
    (saved : q.cast p (q.owner v.ballot) (w.logs p).disk m v = some disk) :
    Sound q proposed (w.vote p v disk) := by
  unfold Quorums.cast at saved
  split at saved <;> try contradiction
  rename_i check
  have allowed := (Bool.and_eq_true_iff.mp check).2
  have keep : ∀ peer, ((w.vote p v disk).logs peer).promises = (w.logs peer).promises := by
    intro peer
    by_cases same : peer = p <;> simp [World.vote, same]

  refine ⟨s.valid, ?_, ?_, ?_, s.unique, ?_⟩
  · intro peer
    by_cases same : peer = p
    · subst peer
      simpa [World.vote] using Recorded.accept (s.recorded p) saved
    · simpa [World.vote, same] using s.recorded peer
  · intro i active
    rw [keep]
    exact s.waiting i active
  · intro i msg old
    apply (s.issued i msg old).keep
    intro peer
    simp only [keep, List.Subset.refl]
  · intro peer x present
    by_cases same : peer = p
    · subst peer
      simp [World.vote] at present
      rcases present with rfl | old
      · refine ⟨?_, m, sent, allowed⟩
        cases m with
        | free => exact direct rfl
        | only name =>
          have value : x.value = name := of_decide_eq_true allowed
          exact (s.issued _ _ sent).input _ (by rw [value])
      · exact s.backed p x old
    · exact s.backed peer x (by simpa [World.vote, same] using present)

end Sound

namespace Run

theorem sound (run : Run q proposed w) : Sound q proposed w := by
  induction run with
  | start valid => exact ⟨valid, fun _ => .empty, by simp, by simp, by simp, by simp⟩
  | prepare _ _ _ _ _ saved ih => exact ih.promise saved
  | invite _ _ _ _ _ active sent input choice ih => exact ih.invite active sent input choice
  | vote _ _ _ _ _ sent direct saved ih => exact ih.vote sent direct saved
  | restart _ p ih =>
    refine ⟨ih.valid, ih.recorded, ?_, fun b m h => (ih.issued b m h).keep
      (fun _ => List.Subset.refl _), ih.unique, ih.backed⟩
    intro i active
    simp only [World.wait] at active
    split at active <;> first | contradiction | exact ih.waiting i active

/-- All the premises used by the agreement proof now follow from saves,
applicant proposals and messages that the coordinator could have sent. -/
def drawing (run : Run q proposed w) : Drawing α where
  rules := q
  valid := run.sound.valid
  logs := w.logs
  recorded := run.sound.recorded
  classic := by
    intro a b x y first second same slow
    obtain ⟨_, left, sent, allowed⟩ := run.sound.backed a x first
    obtain ⟨_, right, other, also⟩ := run.sound.backed b y second
    rw [← same] at other
    have fixed := run.sound.unique _ _ _ sent other
    subst right
    cases left with
    | free =>
      rw [(run.sound.issued _ _ sent).fast rfl] at slow
      contradiction
    | only name =>
      have xv : x.value = name := of_decide_eq_true allowed
      have yv : y.value = name := of_decide_eq_true also
      exact congr (congrArg Vote.mk same) (xv.trans yv.symm)
  authority := by
    intro peer v saved
    obtain ⟨_, message, sent, allowed⟩ := run.sound.backed peer v saved
    obtain ⟨replies, rule, genuine, recovered, narrow⟩ := (run.sound.issued _ _ sent).certificate
    exact ⟨replies, rule, genuine, recovered, narrow _ allowed⟩

theorem validity (run : Run q proposed w) {win : Vote α}
    (chosen : run.drawing.Chosen win) : proposed win.value := by
  obtain ⟨peer, vote⟩ := run.drawing.voter chosen
  exact (run.sound.backed peer win vote).1

end Run
end QuorumKit.Paxos.History.Fast
