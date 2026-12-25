import QuorumKit.Paxos.History.Recovery
import QuorumKit.Paxos.Journal

/-!
# Can a forgotten vote still settle a drawing?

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
structure Shop (α σ : Type) where
  disk : Peer → Compact α σ
  history : State α
  sent : Ballot → Peer → Checkpoint σ
  journal : Peer → List (Journal.Change α σ)

variable {α σ : Type}

namespace Shop

def start (initial : σ) : Shop α σ :=
  ⟨fun _ => Journal.start initial, {}, fun _ _ => ⟨0, initial⟩, fun _ => []⟩

/-- Record only the changes at the peer that saved. The journal never
reads the full history or the promise-time snapshots. -/
def append (shop : Shop α σ) (peer : Peer) (changes : List (Journal.Change α σ))
    (p : Peer) : List (Journal.Change α σ) :=
  if p = peer then shop.journal p ++ changes else shop.journal p

def install (shop : Shop α σ) (peer : Peer) (copy : Checkpoint σ) : Shop α σ :=
  { shop with
    disk := fun p => if p = peer then (shop.disk peer).install copy else shop.disk p
    journal := shop.append peer [.install copy] }

def enter (shop : Shop α σ) (peer : Peer) (phase : Phase α) : Shop α σ :=
  { shop with history := shop.history.enter peer phase }

/-- Record what the full disk would look like after the save. The
refinement proof checks that this write is legal in the full log. -/
def promise (shop : Shop α σ) (group : Configuration) (peer : Peer) (b : Ballot)
    (saved : Compact α σ) : Shop α σ :=
  let full := { (shop.history.logs peer).disk with promised := b }
  { disk := fun p => if p = peer then saved else shop.disk p
    history := shop.history.promise group peer b full
    sent := fun ballot p => if ballot = b ∧ p = peer then saved.checkpoint else shop.sent ballot p
    journal := shop.append peer [.promise b] }

def record (old : Acceptor α) (s : Slot) (v : Vote α) : Acceptor α :=
  ⟨v.ballot, fun i => if i = s then some v else old.accepted i⟩

def vote [DecidableEq α] (shop : Shop α σ) (peer : Peer) (s : Slot) (v : Vote α)
    (saved : Compact α σ) : Shop α σ :=
  let full := record (shop.history.logs peer).disk s v
  { shop with
    disk := fun p => if p = peer then saved else shop.disk p
    history := shop.history.vote peer s v full
    journal := shop.append peer (Journal.vote (shop.disk peer) s v) }

end Shop

variable [DecidableEq α] (group : Configuration) (update : σ → α → σ) (initial : σ)

/-- As in `Step`, a network delivery must come from a real send. The
host can install a copy from any learner, including one that finished
before another vote or checkpoint arrived. A crash takes effect on
either side of a complete save. -/
inductive Event (shop : Shop α σ) : Shop α σ → Prop where
  | install (peer : Peer) (copy : Checkpoint σ)
      (applied : Published group shop.history update initial copy) :
      Event shop (shop.install peer copy)
  | promise (peer : Peer) (b : Ballot) (image : Compact α σ) (member : peer ∈ group.peers)
      (sent : peer = owner group b ∨ ∃ full, (b, full) ∈ (shop.history.logs (owner group b)).promises)
      (saved : (shop.disk peer).prepare b = some image) :
      Event shop (shop.promise group peer b image)
  | freeze (b : Ballot) (rows : Replies α)
      (waiting : shop.history.phase (owner group b) = .waiting b)
      (distinct : (rows.map Prod.fst).Nodup) (enough : rows.length = group.prepareCount)
      (own : owner group b ∈ rows.map Prod.fst) (delivered : shop.history.Genuine b rows) :
      Event shop (shop.enter (owner group b) (.leading b rows))
  | issue (s : Slot) (v : Vote α) (image : Compact α σ) (rows : Replies α) (fresh : α)
      (leader : shop.history.phase (owner group v.ballot) = .leading v.ballot rows)
      (selected : (shop.disk (owner group v.ballot)).select group v.ballot
        (offers rows (shop.sent v.ballot) v.ballot) s fresh = some v)
      (saved : (shop.disk (owner group v.ballot)).accept s v = some image) :
      Event shop (shop.vote (owner group v.ballot) s v image)
  | accept (peer : Peer) (s : Slot) (v : Vote α) (image : Compact α σ) (member : peer ∈ group.peers)
      (sent : shop.history.Issued group s v) (saved : (shop.disk peer).accept s v = some image) :
      Event shop (shop.vote peer s v image)
  | restart (peer : Peer) : Event shop (shop.enter peer .idle)

inductive Run : Shop α σ → Prop where
  | start (valid : group.valid = true) : Run (Shop.start initial)
  | step {shop next} (prior : Run shop) (event : Event group update initial shop next) : Run next

end QuorumKit.Paxos.History.Compaction
