import QuorumKit.ClusterHistory.Model.AppendFailure

/-!
# Application without snapshots

Apply reads the next entry once the replica knows it committed. A crash
or interrupted append loses the local application and commit cursors. After restart the host
can replay from the start of the log. This model records each command
passed to apply, including replay. It does not model the given command's
side effects or the client reply.
-/

namespace QuorumKit.ClusterHistory

structure ApplyRecord where
  peer : Peer
  index : Nat
  entry : Entry

structure Application where
  cluster : Cluster := {}
  applied : Peer → Nat := fun _ => 0
  history : List ApplyRecord := []

inductive Application.Action where
  | raft (action : ClusterHistory.Action)
  | appendFailure (slot : Nat) (disk : AppendDisk)
  | apply (peer : Peer)

def Application.recordApply (app : Application) (peer : Peer) (entry : Entry) : Application :=
  let index := app.applied peer + 1
  { app with applied := fun id => if id = peer then index else app.applied id,
             history := ⟨peer, index, entry⟩ :: app.history }

private def Application.resetCursor (app : Application) (peer : Peer) (id : Peer) : Nat :=
  if id = peer then 0 else app.applied id

def Application.step (voters : List Peer) (app : Application) : Application.Action → Option Application
  | .raft action => do
    let cluster ← ClusterHistory.step voters app.cluster action
    let applied := match action with
      | .crash peer => app.resetCursor peer
      | _ => app.applied
    some { app with cluster, applied }
  | .appendFailure slot disk => do
    let .append append ← app.cluster.network[slot]? | none
    let cluster ← failAppend app.cluster slot disk
    some { app with cluster, applied := app.resetCursor append.recipient }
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

end QuorumKit.ClusterHistory
