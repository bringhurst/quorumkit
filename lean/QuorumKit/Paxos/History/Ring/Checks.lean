import QuorumKit.Paxos.History.Ring.Steps

/-!
# Can one voter appear twice?

B receives [A] twice. Both saves produce [A, B]. A packet claiming
[A, B, B] would need a repeated position on the voting path. Check
what each successful call tells us about the path and the disk.
-/

namespace QuorumKit.Paxos.History.Ring
open QuorumKit.Paxos.Ring

variable {α : Type} {name : String} {config : Configuration} {route : Route}

structure Layout (config : Configuration) (route : Route) : Prop where
  distinct : route.voters.Nodup
  enough : route.voters.length = config.prepareCount
  own : State.owner config route.ballot ∈ route.voters
  member : ∀ p ∈ route.voters, p ∈ config.peers
  quorum : config.acceptCount ≤ config.count route.voters

theorem layout (valid : route.valid name config = true) : Layout config route := by
  simp [Route.valid, Configuration.hasAcceptQuorum] at valid
  obtain ⟨⟨⟨shape, unique⟩, members, _⟩, _, quorum⟩ := valid
  obtain ⟨⟨⟨⟨_, size⟩, _⟩, length⟩, head⟩ := shape
  exact ⟨(List.nodup_append.mp unique).1, length.trans size.symm,
    List.mem_of_mem_head? head, members, quorum⟩

theorem prepared {peer sender : Peer} {disk next : Disk α}
    (saved : disk.prepare name config peer sender route = some next) :
    peer ∈ config.peers ∧ disk.acceptor.prepare route.ballot = some next.acceptor ∧
      next.pinned = some route := by
  simp [Disk.prepare, guard, Option.bind_eq_some_iff] at saved
  obtain ⟨⟨valid, _, member⟩, _, write, rfl⟩ := saved
  exact ⟨(layout valid).member _ member, write, rfl⟩

theorem selected {vote : Vote α} {replies : List (Promise α)} {fresh : α}
    (choice : route.select name config replies fresh = some vote) :
    propose config route.ballot replies fresh = some vote := by
  simp [Route.select, guard, Option.bind_eq_some_iff] at choice
  exact choice.2

variable [DecidableEq α]

structure Hop (config : Configuration) (peer : Peer) (disk next : Disk α)
    (packet out : Packet α) : Prop where
  member : peer ∈ config.peers
  pinned : disk.pinned = some packet.route
  ballot : packet.vote.ballot = packet.route.ballot
  saved : disk.acceptor.accept packet.slot packet.vote = some next.acceptor
  sent : out = { packet with passed := packet.passed ++ [peer] }
  path : out.passed <+: out.route.voters
  distinct : out.passed.Nodup

/-- The sender's prefix has exactly one next position. Appending that
peer produces another prefix of the same route. -/
theorem advanced {disk next : Disk α} {packet out : Packet α} {peer sender}
    (saved : disk.advance name config peer sender packet = some (next, out)) :
    Hop config peer disk next packet out := by
  simp [Disk.advance, guard, Option.bind_eq_some_iff, Packet.expected, Packet.matches] at saved
  obtain ⟨⟨pin, _, valid, _, _, ballot, _, expected⟩, _, write, rfl, rfl⟩ := saved
  simp [Route.nextVoter] at expected
  obtain ⟨passed, atPeer⟩ := expected
  have path : packet.passed ++ [peer] <+: packet.route.voters := by
    rw [List.prefix_iff_eq_take, List.length_append, List.length_singleton, List.take_add_one, atPeer, passed]
    rfl
  have eligible := layout valid
  exact ⟨eligible.member _ (List.mem_of_getElem? atPeer), pin, ballot, write, rfl,
    path, eligible.distinct.sublist path.sublist⟩

end QuorumKit.Paxos.History.Ring
