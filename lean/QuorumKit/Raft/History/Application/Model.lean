import QuorumKit.Raft.History.Model.AppendFailure

/-!
# Application without snapshots

Apply reads the next entry once the replica knows it committed. A crash
or interrupted append loses the local application and commit cursors. After
restart the host can replay from the start of the log. This model keeps the
sequence applied since restart and a history of apply events. A pure fold
of the sequence describes a deterministic state machine. External side
effects and client replies are outside this model.
-/

namespace QuorumKit.Raft.History

structure ApplyRecord where
  peer : Peer
  index : Nat
  entry : Entry

structure Application where
  cluster : Cluster := {}
  appliedEntries : Peer → List Entry := fun _ => []
  history : List ApplyRecord := []

/-- The next read from the log uses this offset. Log indexes start at one. -/
def Application.applied (app : Application) (peer : Peer) : Nat :=
  (app.appliedEntries peer).length

/-- All replicas start from the same value and use the same pure transition. -/
def Application.machineState (app : Application) (peer : Peer) (initial : α)
    (run : α → Entry → α) : α :=
  (app.appliedEntries peer).foldl run initial

inductive Application.Action where
  | raft (action : History.Action)
  | appendFailure (slot : Nat) (disk : AppendDisk)
  | apply (peer : Peer)

def Application.recordApply (app : Application) (peer : Peer) (entry : Entry) : Application :=
  let index := app.applied peer + 1
  { app with appliedEntries := fun id => if id = peer then app.appliedEntries id ++ [entry] else app.appliedEntries id,
             history := ⟨peer, index, entry⟩ :: app.history }

def Application.resetEntries (app : Application) (peer : Peer) (id : Peer) : List Entry :=
  if id = peer then [] else app.appliedEntries id

def Application.step (voters : List Peer) (app : Application) : Application.Action → Option Application
  | .raft action => do
    let cluster ← History.step voters app.cluster action

    -- A crash clears the local replay cursor. The history still records what the
    -- application saw before the crash.
    let appliedEntries := match action with
      | .crash peer => app.resetEntries peer
      | _ => app.appliedEntries
    some { app with cluster, appliedEntries }
  | .appendFailure slot disk => do
    let .append append ← app.cluster.network[slot]? | none
    let cluster ← failAppend app.cluster slot disk
    some { app with cluster, appliedEntries := app.resetEntries append.recipient }
  | .apply peer => do
    let node := app.cluster.nodes peer
    if node.online && app.applied peer < node.committed then do
      let entry ← node.entries[app.applied peer]?
      some (app.recordApply peer entry)
    else none

inductive Application.Reached (voters : List Peer) : Application → Prop
  | initial : Application.Reached voters {}
  | next {before after : Application} (prior : Application.Reached voters before) (action : Application.Action)
      (taken : before.step voters action = some after) : Application.Reached voters after

end QuorumKit.Raft.History
