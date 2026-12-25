import QuorumKit.Paxos.History.Ring.Checks
import QuorumKit.Paxos.History.Ring.Native

/-!
# How can C speak for A?

C heard from B. Only A could have started the chain and only B could
have extended it to [A, B]. Follow each possible send back to a save.
A later prepare can overwrite a disk and leave the earlier packet in
flight. The proof keeps the earlier votes for just this reason.

The argument needs honest senders, authenticated neighbors and a disk
that survives restart. A dishonest B could simply invent A's vote.
See Ring Paxos, §4.3, Algorithm 3 and Paxos Made Simple, §2.2.
-/

namespace QuorumKit.Paxos.History.Ring
open QuorumKit.Paxos.Ring

variable {α : Type} {name : String} {config : Configuration} {world : World α}

/-- A sender can speak for exactly the positions it has traversed. -/
structure Backed (state : State α) (sender : Peer) (packet : Packet α) : Prop where
  path : packet.passed <+: packet.route.voters
  distinct : packet.passed.Nodup
  last : sender ∈ packet.passed
  saved : ∀ p ∈ packet.passed, (packet.slot, packet.vote) ∈ (state.logs p).votes

variable [DecidableEq α]

structure Sound (config : Configuration) (world : World α) : Prop where
  reached : Reached config world.direct
  started : ∀ r ∈ world.routes, ∃ disk,
    (r.ballot, disk) ∈ (world.direct.logs (State.owner config r.ballot)).promises
  fixed : ∀ r ∈ world.routes, ∀ s ∈ world.routes, r.ballot = s.ballot → r = s
  pinned : ∀ p r, world.pins p = some r → r ∈ world.routes
  routed : ∀ p packet, (p, packet) ∈ world.sent → packet.route ∈ world.routes
  backed : ∀ p packet, (p, packet) ∈ world.sent → Backed world.direct p packet

namespace Sound

/-- Project one event onto ordinary Paxos. All older sends still have
matching votes and all older routes still have their owner's promise. -/
private theorem keep (prior : Sound config world) {next : State α}
    (event : Step config world.direct next) : Sound config { world with direct := next } where
  reached := .step prior.reached event
  started := by
    intro r sent
    obtain ⟨disk, saved⟩ := prior.started r sent
    exact ⟨disk, event.promises _ saved⟩
  fixed := prior.fixed
  pinned := prior.pinned
  routed := prior.routed
  backed := by
    intro p packet seen
    have old := prior.backed p packet seen
    exact ⟨old.path, old.distinct, old.last, fun id member => event.votes _ (old.saved id member)⟩

private theorem pin (prior : Sound config world) {peer : Peer} {route : Route} {next : Disk α}
    (sent : peer = State.owner config route.ballot ∨ route ∈ world.routes)
    (saved : (world.disk peer).prepare name config peer (State.owner config route.ballot) route = some next) :
    Sound config (world.pin config peer route next) := by
  obtain ⟨member, write, pinned⟩ := prepared saved
  have event : Step config world.direct (world.pin config peer route next).direct :=
    .promise peer route.ballot next.acceptor member (sent.imp_right (prior.started route)) write
  have old := prior.keep event

  -- A route starts with a strict increase on the owner's own disk.
  -- A follower can only repeat a route that started there.
  have unique : ∀ r ∈ world.routes, route.ballot = r.ballot → route = r := by
    intro r present same
    rcases sent with rfl | earlier
    · obtain ⟨_, promised⟩ := prior.started r present
      rw [← same] at promised
      have floor := ((prior.reached.recorded _).report promised).floor
      have higher := (promise_keeps_vote write).1
      exact (UInt64.not_lt.mpr floor higher).elim
    · exact prior.fixed route earlier r present same

  refine ⟨old.reached, ?_, ?_, ?_, ?_, old.backed⟩
  · intro r present
    rcases List.mem_cons.mp present with rfl | earlier
    · rcases sent with rfl | earlier
      · exact ⟨(world.direct.logs (State.owner config r.ballot)).disk,
          by simp [World.pin, State.promise]⟩
      · exact old.started _ earlier
    · exact old.started _ earlier
  · intro r present s other same
    rcases List.mem_cons.mp present with rfl | a <;> rcases List.mem_cons.mp other with rfl | b
    · rfl
    · exact unique _ b same
    · exact (unique _ a same.symm).symm
    · exact prior.fixed _ a _ b same
  · intro p r present
    simp only [World.pin, pinned] at present
    split at present
    · cases present
      exact List.mem_cons_self
    · exact List.mem_cons_of_mem _ (prior.pinned p r present)
  · intro p packet delivered
    exact List.mem_cons_of_mem _ (prior.routed p packet delivered)

/-- The only new vote on this step is the last one in the prefix. -/
private theorem publish (prior : Sound config world) {peer : Peer} {next : Disk α}
    {packet out : Packet α} (hop : Hop config peer (world.disk peer) next packet out)
    (earlier : ∀ p ∈ packet.passed, (packet.slot, packet.vote) ∈ (world.direct.logs p).votes)
    (event : Step config world.direct (world.direct.vote peer packet.slot packet.vote next.acceptor)) :
    Sound config (world.save peer next out) := by
  have old := prior.keep event
  have same := hop.sent
  subst out
  refine ⟨old.reached, old.started, old.fixed, old.pinned, ?_, ?_⟩
  · intro sender sent member
    rcases List.mem_cons.mp member with equal | before
    · obtain ⟨rfl, rfl⟩ := Prod.mk.inj equal
      exact prior.pinned _ _ hop.pinned
    · exact prior.routed _ _ before

  intro sender sent member
  rcases List.mem_cons.mp member with equal | before
  · obtain ⟨rfl, rfl⟩ := Prod.mk.inj equal
    refine ⟨hop.path, hop.distinct, by simp, ?_⟩
    intro p passed
    rcases List.mem_append.mp passed with previous | last
    · exact event.votes p (earlier p previous)
    · obtain rfl := List.mem_singleton.mp last
      simp [World.save, State.vote]
  · exact old.backed _ _ before

end Sound

namespace Run

theorem sound (run : Run name config world) : Sound config world := by
  induction run with
  | start valid => exact ⟨.start valid, by simp, by simp, by simp, by simp, by simp⟩
  | prepare _ _ _ _ started saved ih => exact ih.pin started saved
  | freeze _ route rows waiting _ valid ordered sent ih =>
    have shape := layout valid
    apply ih.keep
    apply Step.freeze route.ballot rows waiting _ _ _ sent
    · rw [ordered]
      exact shape.distinct
    · rw [← List.length_map (f := Prod.fst), ordered]
      exact shape.enough
    · rw [ordered]
      exact shape.own
  | issue _ route rows fresh vote next out leader choice saved ih =>
    have hop := advanced saved
    have same : vote.ballot = route.ballot := hop.ballot
    refine ih.publish hop (by simp [first]) ?_
    apply Step.issue 1 vote next.acceptor rows fresh (by decide) leader _ hop.saved
    have proposed := selected choice
    rwa [← same] at proposed
  | forward _ peer sender packet next out delivered saved ih =>
    have hop := advanced saved
    have chain := ih.backed sender packet delivered
    have issued := ih.reached.execution.source sender _ _ (chain.saved sender chain.last)
    exact ih.publish hop chain.saved (.accept peer _ _ next.acceptor hop.member issued hop.saved)
  | restart _ peer ih => exact ih.keep (.restart peer)

/-- A new route needs a new ballot. This also covers messages left
in flight by earlier incarnations of the coordinator. -/
theorem one_route (run : Run name config world) {a b : Peer} {x y : Packet α}
    (left : (a, x) ∈ world.sent) (right : (b, y) ∈ world.sent)
    (same : x.route.ballot = y.route.ballot) : x.route = y.route :=
  run.sound.fixed _ (run.sound.routed _ _ left) _ (run.sound.routed _ _ right) same

/-- The last voter can announce only a choice in the ordinary execution. -/
theorem chosen (run : Run name config world) {peer : Peer} {packet : Packet α}
    (sent : (peer, packet) ∈ world.sent) (complete : packet.complete name config peer = true) :
    run.sound.reached.execution.Chosen packet.slot packet.vote := by
  simp only [Packet.complete, Packet.matches, Bool.and_eq_true_iff, beq_iff_eq] at complete
  obtain ⟨⟨⟨⟨⟨valid, _⟩, _⟩, _⟩, same⟩, _⟩ := complete
  have chain := run.sound.backed peer packet sent
  refine ⟨packet.passed, ?_, chain.saved⟩
  rw [same]
  exact (layout valid).quorum

end Run

/-- C can send its decision to D. Each relay must first hear that
same decision from its predecessor. No relay contributes a vote. -/
inductive Notice (name : String) (config : Configuration) (world : World α)
    (packet : Packet α) : Peer → Prop where
  | announce (peer : Peer) (saved : (peer, packet) ∈ world.sent)
      (last : packet.complete name config peer = true) : Notice name config world packet peer
  | relay {sender : Peer} (prior : Notice name config world packet sender) (peer : Peer)
      (received : packet.notice name config peer sender = true) : Notice name config world packet peer

theorem Notice.chosen {packet : Packet α} {peer : Peer} (notice : Notice name config world packet peer)
    (run : Run name config world) : run.sound.reached.execution.Chosen packet.slot packet.vote := by
  induction notice with
  | announce _ saved last => exact run.chosen saved last
  | relay _ _ _ ih => exact ih

end QuorumKit.Paxos.History.Ring
