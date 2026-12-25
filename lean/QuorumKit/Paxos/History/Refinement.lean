import QuorumKit.Paxos.History.Compaction

/-!
# Can we replay the shop with a full notebook?

B closes slot 1 and votes in slot 2. Leave the first vote in the proof's
notebook. The installation does nothing there. The second vote must still
pass the ordinary acceptor check. Try this for every event in a finite run.
-/

namespace QuorumKit.Paxos.History.Compaction
open State

variable {α σ : Type} [DecidableEq α] {group : Configuration} {update : σ → α → σ}
  {initial : σ} {shop next : Shop α σ}

structure Refines (group : Configuration) (update : σ → α → σ) (initial : σ) (shop : Shop α σ) : Prop where
  reached : Reached group shop.history
  disk : ∀ p, shop.disk p = trim (shop.disk p).checkpoint (shop.history.logs p).disk
  current : ∀ p, Published group shop.history update initial (shop.disk p).checkpoint
  sent : ∀ b p, Published group shop.history update initial (shop.sent b p)

namespace Refines

variable (prior : Refines group update initial shop)
include prior

private theorem enter {peer phase} (step : Step group shop.history (shop.history.enter peer phase)) :
    Refines group update initial (shop.enter peer phase) :=
  ⟨.step prior.reached step, prior.disk, fun p => (prior.current p).keep step,
    fun b p => (prior.sent b p).keep step⟩

private theorem install {copy : Checkpoint σ} (peer : Peer)
    (applied : Published group shop.history update initial copy) :
    Refines group update initial (shop.install peer copy) := by
  refine ⟨prior.reached, ?_, ?_, prior.sent⟩
  · intro p
    by_cases same : p = peer
    · subst p
      simp only [Shop.install, ↓reduceIte]
      rw [prior.disk peer, trim.install]
      rfl
    · simpa [Shop.install, same] using prior.disk p
  · intro p
    by_cases same : p = peer
    · subst p
      simp only [Shop.install, ↓reduceIte, Compact.install]
      split
      · exact applied
      · exact prior.current peer
    · simpa [Shop.install, same] using prior.current p

private theorem promise {peer b image} (member : peer ∈ group.peers)
    (sent : peer = owner group b ∨ ∃ full, (b, full) ∈ (shop.history.logs (owner group b)).promises)
    (saved : (shop.disk peer).prepare b = some image) :
    Refines group update initial (shop.promise group peer b image) := by
  rw [prior.disk peer, trim.prepare] at saved
  obtain ⟨full, legal, rfl⟩ := Option.map_eq_some_iff.mp saved
  obtain ⟨_, rfl⟩ := promise_keeps_vote legal
  have step := Step.promise (state := shop.history) peer b _ member sent legal

  refine ⟨.step prior.reached step, ?_, ?_, ?_⟩
  · intro p
    by_cases same : p = peer
    · subst p
      simp [Shop.promise, State.promise, trim]
    · simpa [Shop.promise, State.promise, same] using prior.disk p
  · intro p
    apply Published.keep _ step
    by_cases same : p = peer <;> simpa [Shop.promise, same, trim] using prior.current p
  · intro ballot p
    apply Published.keep _ step
    simp only [Shop.promise]
    split
    · exact prior.current peer
    · exact prior.sent ballot p

/-- Both the owner and a remote voter use the same local save. Only
its justification in the full history differs. -/
private theorem vote {peer s v image} (saved : (shop.disk peer).accept s v = some image)
    (justify : ∀ full, (shop.history.logs peer).disk.accept s v = some full →
      Step group shop.history (shop.history.vote peer s v full)) :
    Refines group update initial (shop.vote peer s v image) := by
  rw [prior.disk peer] at saved
  rcases Nat.lt_or_ge (shop.disk peer).checkpoint.cut s with live | closed
  case inr =>
    rw [trim.closed _ _ _ closed] at saved
    contradiction

  rw [trim.accept _ _ _ live] at saved
  obtain ⟨full, legal, rfl⟩ := Option.map_eq_some_iff.mp saved
  have step := justify _ legal
  have fullImage : full = Shop.record (shop.history.logs peer).disk s v := by
    simp [Acceptor.accept] at legal
    exact legal.2.symm
  subst full

  refine ⟨.step prior.reached step, ?_, ?_, fun b p => (prior.sent b p).keep step⟩
  · intro p
    by_cases same : p = peer
    · subst p
      simp [Shop.vote, State.vote, trim]
    · simpa [Shop.vote, State.vote, same] using prior.disk p
  · intro p
    apply Published.keep _ step
    by_cases same : p = peer <;> simpa [Shop.vote, same, trim] using prior.current p

theorem advance (event : Event group update initial shop next) : Refines group update initial next := by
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
theorem Run.refines (run : Run group update initial shop) : Refines group update initial shop := by
  induction run with
  | start valid =>
    have empty : Published group (α := α) {} update initial ⟨0, initial⟩ := ⟨[], [], .empty, rfl⟩
    refine ⟨.start valid, ?_, fun _ => empty, fun _ _ => empty⟩
    intro p
    simp [Shop.start, Journal.start, trim, Acceptor.afterCut]
    funext s
    by_cases positive : 0 < s <;> simp [positive]
  | step _ event ih => exact ih.advance event

/-- A delayed promise carries the cut from its own save. The only event
that could overwrite that record needs a strictly higher ballot. -/
theorem Event.frozen (event : Event group update initial shop next)
    (run : Run group update initial shop) {p b full}
    (sent : (b, full) ∈ (shop.history.logs p).promises) : next.sent b p = shop.sent b p := by
  cases event with
  | promise peer ballot image _ _ saved =>
    simp only [Shop.promise]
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
theorem Event.cut (event : Event group update initial shop next) (p : Peer) :
    (shop.disk p).checkpoint.cut ≤ (next.disk p).checkpoint.cut := by
  cases event with
  | install peer copy _ =>
    by_cases same : p = peer
    · subst p
      simp only [Shop.install, ↓reduceIte, Compact.install]
      split
      · exact Nat.le_of_lt (by assumption)
      · exact Nat.le_refl _
    · simp [Shop.install, same]
  | promise _ _ _ _ _ saved =>
    obtain ⟨_, _, rfl⟩ := Option.map_eq_some_iff.mp saved
    simp only [Shop.promise]
    split <;> simp_all
  | accept _ _ _ _ _ _ saved | issue _ _ _ _ _ _ _ saved =>
    unfold Compact.accept at saved
    split at saved
    · obtain ⟨_, _, rfl⟩ := Option.map_eq_some_iff.mp saved
      simp only [Shop.vote]
      split <;> simp_all
    · contradiction
  | freeze | restart => exact Nat.le_refl _

/-- A choice can outlive every physical copy of its votes. -/
theorem Event.votes (event : Event group update initial shop next) (peer : Peer) :
    (shop.history.logs peer).votes ⊆ (next.history.logs peer).votes := by
  cases event <;>
    simp [Shop.install, Shop.promise, Shop.vote, Shop.enter, State.promise, State.vote, State.enter] <;>
    split <;> simp_all

theorem Event.keep (event : Event group update initial shop next) {known orders}
    (printed : Delivery group shop.history known orders) : Delivery group next.history known orders :=
  printed.keep_votes event.votes

/-- Include deliveries made before a restart or a transfer. The complete
notebook still contains every vote the learner used. -/
theorem Run.prefix_agreement (run : Run group update initial shop) {observed : List (List α)}
    (heard : ∀ xs ∈ observed, ∃ known, Delivery group shop.history known xs) :
    Specification.PrefixAgreement observed :=
  Delivery.prefix_agreement run.refines.reached heard

end QuorumKit.Paxos.History.Compaction
