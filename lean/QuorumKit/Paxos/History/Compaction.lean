import QuorumKit.Paxos.History.Recovery
import QuorumKit.Paxos.Journal

/-!
# Can a promise still report a vote after the disk drops it?

B promises C, installs a checkpoint and restarts. C now opens B's old
reply. Ask which cut C sees. Record the checkpoint at the promise and
keep it with the votes the proof already remembers. The running peer
uses only its compact disk and messages. See *Paxos Made Moderately
Complex*, §4.2.
-/

namespace QuorumKit.Paxos.History.Compaction
open State

/-- The proof keeps the full history beside the actual disks. `sent`
records the cut in each promise, even after the peer advances its cut. -/
structure Cluster (α σ : Type) where
  disk : Peer → Compact α σ
  history : State α
  sent : Ballot → Peer → Checkpoint σ
  journal : Peer → List (Journal.Change α σ)

variable {α σ : Type}

namespace Cluster

def start (initial : σ) : Cluster α σ :=
  ⟨fun _ => Journal.start initial, {}, fun _ _ => ⟨0, initial⟩, fun _ => []⟩

/-- Record only the changes at the peer that saved. The journal never
reads the full history or the promise-time snapshots. -/
def append (cluster : Cluster α σ) (peer : Peer) (changes : List (Journal.Change α σ))
    (p : Peer) : List (Journal.Change α σ) :=
  if p = peer then cluster.journal p ++ changes else cluster.journal p

def install (cluster : Cluster α σ) (peer : Peer) (copy : Checkpoint σ) : Cluster α σ :=
  { cluster with
    disk := fun p => if p = peer then (cluster.disk peer).install copy else cluster.disk p
    journal := cluster.append peer [.install copy] }

def enter (cluster : Cluster α σ) (peer : Peer) (phase : Phase α) : Cluster α σ :=
  { cluster with history := cluster.history.enter peer phase }

/-- Record what the full disk would look like after the save. The
refinement proof checks that this write is legal in the full log. -/
def promise (cluster : Cluster α σ) (group : Configuration) (peer : Peer) (b : Ballot)
    (saved : Compact α σ) : Cluster α σ :=
  let full := { (cluster.history.logs peer).disk with promised := b }
  { disk := fun p => if p = peer then saved else cluster.disk p
    history := cluster.history.promise group peer b full
    sent := fun ballot p => if ballot = b ∧ p = peer then saved.checkpoint else cluster.sent ballot p
    journal := cluster.append peer [.promise b] }

def record (old : Acceptor α) (s : Slot) (v : Vote α) : Acceptor α :=
  ⟨v.ballot, fun i => if i = s then some v else old.accepted i⟩

def vote [DecidableEq α] (cluster : Cluster α σ) (peer : Peer) (s : Slot) (v : Vote α)
    (saved : Compact α σ) : Cluster α σ :=
  let full := record (cluster.history.logs peer).disk s v
  { cluster with
    disk := fun p => if p = peer then saved else cluster.disk p
    history := cluster.history.vote peer s v full
    journal := cluster.append peer (Journal.vote (cluster.disk peer) s v) }

end Cluster

variable [DecidableEq α] (group : Configuration) (update : σ → α → σ) (initial : σ)

/-- As in `Step`, a network delivery must come from a real send. The
host can install a copy from any learner, including one that finished
before another vote or checkpoint arrived. A crash takes effect on
either side of a complete save. -/
inductive Event (cluster : Cluster α σ) : Cluster α σ → Prop where
  | install (peer : Peer) (copy : Checkpoint σ)
      (applied : Published group cluster.history update initial copy) :
      Event cluster (cluster.install peer copy)
  | promise (peer : Peer) (b : Ballot) (image : Compact α σ) (member : peer ∈ group.peers)
      (sent : peer = owner group b ∨ ∃ full, (b, full) ∈ (cluster.history.logs (owner group b)).promises)
      (saved : (cluster.disk peer).prepare b = some image) :
      Event cluster (cluster.promise group peer b image)
  | freeze (b : Ballot) (rows : Replies α)
      (waiting : cluster.history.phase (owner group b) = .waiting b)
      (distinct : (rows.map Prod.fst).Nodup) (enough : rows.length = group.prepareCount)
      (own : owner group b ∈ rows.map Prod.fst) (delivered : cluster.history.Genuine b rows) :
      Event cluster (cluster.enter (owner group b) (.leading b rows))
  | issue (s : Slot) (v : Vote α) (image : Compact α σ) (rows : Replies α) (fresh : α)
      (leader : cluster.history.phase (owner group v.ballot) = .leading v.ballot rows)
      (selected : (cluster.disk (owner group v.ballot)).select group v.ballot
        (offers rows (cluster.sent v.ballot) v.ballot) s fresh = some v)
      (saved : (cluster.disk (owner group v.ballot)).accept s v = some image) :
      Event cluster (cluster.vote (owner group v.ballot) s v image)
  | accept (peer : Peer) (s : Slot) (v : Vote α) (image : Compact α σ) (member : peer ∈ group.peers)
      (sent : cluster.history.Issued group s v) (saved : (cluster.disk peer).accept s v = some image) :
      Event cluster (cluster.vote peer s v image)
  | restart (peer : Peer) : Event cluster (cluster.enter peer .idle)

inductive Run : Cluster α σ → Prop where
  | start (valid : group.valid = true) : Run (Cluster.start initial)
  | step {cluster next} (prior : Run cluster) (event : Event group update initial cluster next) : Run next

end QuorumKit.Paxos.History.Compaction
