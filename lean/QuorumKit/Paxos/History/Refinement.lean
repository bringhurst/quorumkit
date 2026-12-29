import QuorumKit.Paxos.History.Compaction

/-!
# Can we replay the log with a full notebook?

B closes slot 1 and votes in slot 2. Leave the first vote in the proof's
notebook. The installation does nothing there. The second vote must still
pass the ordinary acceptor check. Try this for every event in a finite run.
-/

namespace QuorumKit.Paxos.History.Compaction
open State

variable {α σ : Type} [DecidableEq α] {group : Configuration} {update : σ → α → σ}
  {initial : σ} {cluster next : Cluster α σ}

structure Refines (group : Configuration) (update : σ → α → σ) (initial : σ) (cluster : Cluster α σ) : Prop where
  reached : Reached group cluster.history
  disk : ∀ p, cluster.disk p = trim (cluster.disk p).checkpoint (cluster.history.logs p).disk
  current : ∀ p, Published group cluster.history update initial (cluster.disk p).checkpoint
  sent : ∀ b p, Published group cluster.history update initial (cluster.sent b p)

namespace Refines

variable (prior : Refines group update initial cluster)
include prior

private theorem enter {peer phase} (step : Step group cluster.history (cluster.history.enter peer phase)) :
    Refines group update initial (cluster.enter peer phase) :=
  ⟨.step prior.reached step, prior.disk, fun p => (prior.current p).keep step,
    fun b p => (prior.sent b p).keep step⟩

private theorem install {copy : Checkpoint σ} (peer : Peer)
    (applied : Published group cluster.history update initial copy) :
    Refines group update initial (cluster.install peer copy) := by
  refine ⟨prior.reached, ?_, ?_, prior.sent⟩
  · intro p
    by_cases same : p = peer
    · subst p
      simp only [Cluster.install, ↓reduceIte]
      rw [prior.disk peer, trim.install]
      rfl
    · simpa [Cluster.install, same] using prior.disk p
  · intro p
    by_cases same : p = peer
    · subst p
      simp only [Cluster.install, ↓reduceIte, Compact.install]
      split
      · exact applied
      · exact prior.current peer
    · simpa [Cluster.install, same] using prior.current p

private theorem promise {peer b image} (member : peer ∈ group.peers)
    (sent : peer = owner group b ∨ ∃ full, (b, full) ∈ (cluster.history.logs (owner group b)).promises)
    (saved : (cluster.disk peer).prepare b = some image) :
    Refines group update initial (cluster.promise group peer b image) := by
  rw [prior.disk peer, trim.prepare] at saved
  obtain ⟨full, legal, rfl⟩ := Option.map_eq_some_iff.mp saved
  obtain ⟨_, rfl⟩ := promise_keeps_vote legal
  have step := Step.promise (state := cluster.history) peer b _ member sent legal

  refine ⟨.step prior.reached step, ?_, ?_, ?_⟩
  · intro p
    by_cases same : p = peer
    · subst p
      simp [Cluster.promise, State.promise, trim]
    · simpa [Cluster.promise, State.promise, same] using prior.disk p
  · intro p
    apply Published.keep _ step
    by_cases same : p = peer <;> simpa [Cluster.promise, same, trim] using prior.current p
  · intro ballot p
    apply Published.keep _ step
    simp only [Cluster.promise]
    split
    · exact prior.current peer
    · exact prior.sent ballot p

/-- Both the owner and a remote voter use the same local save. Only
its justification in the full history differs. -/
private theorem vote {peer s v image} (saved : (cluster.disk peer).accept s v = some image)
    (justify : ∀ full, (cluster.history.logs peer).disk.accept s v = some full →
      Step group cluster.history (cluster.history.vote peer s v full)) :
    Refines group update initial (cluster.vote peer s v image) := by
  rw [prior.disk peer] at saved
  rcases Nat.lt_or_ge (cluster.disk peer).checkpoint.cut s with live | closed
  case inr =>
    rw [trim.closed _ _ _ closed] at saved
    contradiction

  rw [trim.accept _ _ _ live] at saved
  obtain ⟨full, legal, rfl⟩ := Option.map_eq_some_iff.mp saved
  have step := justify _ legal
  have fullImage : full = Cluster.record (cluster.history.logs peer).disk s v := by
    simp [Acceptor.accept] at legal
    exact legal.2.symm
  subst full

  refine ⟨.step prior.reached step, ?_, ?_, fun b p => (prior.sent b p).keep step⟩
  · intro p
    by_cases same : p = peer
    · subst p
      simp [Cluster.vote, State.vote, trim]
    · simpa [Cluster.vote, State.vote, same] using prior.disk p
  · intro p
    apply Published.keep _ step
    by_cases same : p = peer <;> simpa [Cluster.vote, same, trim] using prior.current p

theorem advance (event : Event group update initial cluster next) : Refines group update initial next := by
  cases event with
  | install peer _ applied => exact prior.install peer applied
  | promise _ _ _ member sent saved => exact prior.promise member sent saved
  | freeze b rows waiting distinct enough own delivered =>
    exact prior.enter (.freeze b rows waiting distinct enough own delivered)
  | restart peer => exact prior.enter (.restart peer)
  | accept peer s v _ member sent saved =>
    exact prior.vote saved (fun full legal => .accept peer s v full member sent legal)
  | issue s v _ rows fresh leader selected saved =>
    obtain ⟨_, _, live, proposal⟩ := offers.selection selected
    have positive := Nat.lt_of_le_of_lt (Nat.zero_le _) live
    exact prior.vote saved (fun full legal => .issue s v full rows fresh positive leader proposal legal)

end Refines

/-- Every compact run has a full history with the same promises and
suffix votes. Every local or reported checkpoint has a delivery witness. -/
theorem Run.refines (run : Run group update initial cluster) : Refines group update initial cluster := by
  induction run with
  | start valid =>
    have empty : Published group (α := α) {} update initial ⟨0, initial⟩ := ⟨[], [], .empty, rfl⟩
    refine ⟨.start valid, ?_, fun _ => empty, fun _ _ => empty⟩
    intro p
    simp [Cluster.start, Journal.start, trim, Acceptor.afterCut]
    funext s
    by_cases positive : 0 < s <;> simp [positive]
  | step _ event ih => exact ih.advance event

/-- A delayed promise carries the cut from its own save. The only event
that could overwrite that record needs a strictly higher ballot. -/
theorem Event.frozen (event : Event group update initial cluster next)
    (run : Run group update initial cluster) {p b full}
    (sent : (b, full) ∈ (cluster.history.logs p).promises) : next.sent b p = cluster.sent b p := by
  cases event with
  | promise peer ballot image _ _ saved =>
    simp only [Cluster.promise]
    split
    · rename_i same
      obtain ⟨rfl, rfl⟩ := same
      have floor := ((run.refines.reached.recorded p).report sent).floor
      rw [run.refines.disk p, trim.prepare] at saved
      obtain ⟨_, legal, _⟩ := Option.map_eq_some_iff.mp saved
      exact (UInt64.not_lt.mpr floor (promise_keeps_vote legal).1).elim
    · rfl
  | install | freeze | issue | accept | restart => rfl

/-- A stale installation, a save during transfer and a restart all
leave the peer at least as far along as it was. -/
theorem Event.cut (event : Event group update initial cluster next) (p : Peer) :
    (cluster.disk p).checkpoint.cut ≤ (next.disk p).checkpoint.cut := by
  cases event with
  | install peer copy _ =>
    by_cases same : p = peer
    · subst p
      simp only [Cluster.install, ↓reduceIte, Compact.install]
      split
      · exact Nat.le_of_lt (by assumption)
      · exact Nat.le_refl _
    · simp [Cluster.install, same]
  | promise _ _ _ _ _ saved =>
    obtain ⟨_, _, rfl⟩ := Option.map_eq_some_iff.mp saved
    simp only [Cluster.promise]
    split <;> simp_all
  | accept _ _ _ _ _ _ saved | issue _ _ _ _ _ _ _ saved =>
    unfold Compact.accept at saved
    split at saved
    · obtain ⟨_, _, rfl⟩ := Option.map_eq_some_iff.mp saved
      simp only [Cluster.vote]
      split <;> simp_all
    · contradiction
  | freeze | restart => exact Nat.le_refl _

/-- A choice can outlive every physical copy of its votes. -/
theorem Event.votes (event : Event group update initial cluster next) (peer : Peer) :
    (cluster.history.logs peer).votes ⊆ (next.history.logs peer).votes := by
  cases event <;>
    simp [Cluster.install, Cluster.promise, Cluster.vote, Cluster.enter, State.promise, State.vote, State.enter] <;>
    split <;> simp_all

theorem Event.keep (event : Event group update initial cluster next) {known commands}
    (printed : Delivery group cluster.history known commands) : Delivery group next.history known commands :=
  printed.keep_votes event.votes

/-- Include deliveries made before a restart or a transfer. The complete
notebook still contains every vote the learner used. -/
theorem Run.prefix_agreement (run : Run group update initial cluster) {observed : List (List α)}
    (heard : ∀ xs ∈ observed, ∃ known, Delivery group cluster.history known xs) :
    Specification.PrefixAgreement observed :=
  Delivery.prefix_agreement run.refines.reached heard

end QuorumKit.Paxos.History.Compaction
