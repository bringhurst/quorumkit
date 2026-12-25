import QuorumKit.Paxos.Ring
import QuorumKit.Paxos.History.Reachable

/-!
# Who can put B on the list?

B saves Steve just before a power cut. The network can lose B's
packet, deliver it twice or keep it until the next ballot. An honest
B can only send a packet produced by its own save. Record those sends
and project the writes onto the ordinary Paxos step model.

See Ring Paxos, §4.3, Algorithm 3, tasks 2 through 4.
-/

namespace QuorumKit.Paxos.History.Ring
open QuorumKit.Paxos.Ring

/-- `pins` survive restart with the local acceptor. `routes` and `sent`
record possible sends. A delayed packet can outlive the sender's pin. -/
structure World (α : Type) where
  direct : State α := {}
  pins : Peer → Option Route := fun _ => none
  routes : List Route := []
  sent : List (Peer × Packet α) := []

namespace World
variable {α : Type}

def disk (world : World α) (peer : Peer) : Disk α :=
  ⟨(world.direct.logs peer).disk, world.pins peer⟩

def enter (world : World α) (peer : Peer) (phase : Phase α) : World α :=
  { world with direct := world.direct.enter peer phase }

def pin (world : World α) (config : Configuration) (peer : Peer) (route : Route)
    (next : Disk α) : World α :=
  { world with
    direct := world.direct.promise config peer route.ballot next.acceptor
    pins := fun p => if p = peer then next.pinned else world.pins p
    routes := route :: world.routes }

def save (world : World α) (peer : Peer) (next : Disk α) (out : Packet α) : World α :=
  { world with
    direct := world.direct.vote peer out.slot out.vote next.acceptor
    sent := (peer, out) :: world.sent }

end World

variable {α : Type} [DecidableEq α]

def first (config : Configuration) (route : Route) (vote : Vote α) : Packet α :=
  ⟨route, State.owner config vote.ballot, 1, vote, []⟩

/-- A coordinator saves a fresh promise and its proposed route first.
A restart loses the prepare table. A new attempt needs a higher ballot. -/
inductive Run (name : String) (config : Configuration) : World α → Prop where
  | start (valid : config.valid = true) : Run name config {}
  | prepare {world} (prior : Run name config world) (route : Route) (peer : Peer) (next : Disk α)
      (started : peer = State.owner config route.ballot ∨ route ∈ world.routes)
      (saved : (world.disk peer).prepare name config peer (State.owner config route.ballot) route = some next) :
      Run name config (world.pin config peer route next)
  | freeze {world} (prior : Run name config world) (route : Route) (rows : Replies α)
      (waiting : world.direct.phase (State.owner config route.ballot) = .waiting route.ballot)
      (pinned : world.pins (State.owner config route.ballot) = some route)
      (valid : route.valid name config = true) (ordered : rows.map Prod.fst = route.voters)
      (sent : world.direct.Genuine route.ballot rows) :
      Run name config (world.enter (State.owner config route.ballot) (.leading route.ballot rows))
  | issue {world} (prior : Run name config world) (route : Route) (rows : Replies α) (fresh : α)
      (vote : Vote α) (next : Disk α) (out : Packet α)
      (leader : world.direct.phase (State.owner config vote.ballot) = .leading vote.ballot rows)
      (selected : route.select name config (State.project rows vote.ballot 1) fresh = some vote)
      (saved : (world.disk (State.owner config vote.ballot)).advance name config
        (State.owner config vote.ballot) none (first config route vote) = some (next, out)) :
      Run name config (world.save (State.owner config vote.ballot) next out)
  | forward {world} (prior : Run name config world) (peer sender : Peer) (packet : Packet α)
      (next : Disk α) (out : Packet α) (delivered : (sender, packet) ∈ world.sent)
      (saved : (world.disk peer).advance name config peer (some sender) packet = some (next, out)) :
      Run name config (world.save peer next out)
  | restart {world} (prior : Run name config world) (peer : Peer) :
      Run name config (world.enter peer .idle)

end QuorumKit.Paxos.History.Ring
