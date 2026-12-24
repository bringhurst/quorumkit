import QuorumKit.Raft.History.Client.ClientHistory
import QuorumKit.Raft.History.Read.ReadIndex

/-!
# Replies from fresh quorum reads

A read can arrive at one replica and get its index from another. The
reply carries the index it actually observed. Later reads can reuse that
index. Writes that start after the reply need a new entry past it.
-/

namespace QuorumKit.Raft.History.Client

/-- Sample the applied value and its index at the serving replica. The
caller first waits for a read index from the leader's fresh round. -/
def replyFromReplica (app : Application) (machine : Machine α) (peer : Peer) (id : Nat) : Reply α :=
  ⟨id, app.applied peer, .value (app.machineState peer machine.initial machine.apply)⟩

/-- Applied results stay correct at their index as the committed sequence
grows. This also applies if the serving replica restarts after replying. -/
theorem replica_reply_agrees {voters response final} (atResponse : Application.Reached voters response)
    (later : StorageContinues voters response.cluster final) (machine : Machine α) (peer : Peer) (id : Nat) :
    let reply := replyFromReplica response machine peer id
    reply.index ≤ (committedEntries final.commits).length ∧ reply.agreesWith machine (committedEntries final.commits) .read := by
  -- The replica has applied a prefix of the committed log. A later commit can extend that
  -- log without changing what the replica read.
  have included := (atResponse.applied_prefix peer).trans (later.committed_entries_grow atResponse.cluster_reached)
  refine ⟨included.length_le, ?_⟩
  change Result.value ((response.appliedEntries peer).foldl machine.apply machine.initial) =
    Result.value (((committedEntries final.commits).take (response.applied peer)).foldl machine.apply machine.initial)
  exact congrArg (fun entries => Result.value (entries.foldl machine.apply machine.initial))
    (List.prefix_iff_eq_take.mp included)

/-- The response from a forwarded read fits its caller's interval. Its
index reaches all commits recorded before invocation, even when the
leader samples it later and the follower applies beyond it. -/
theorem fresh_read_response {voters invocation arrived checked response leader}
    (round : FreshReadRound voters arrived checked leader) (atInvocation : StorageReached voters invocation)
    (atResponse : Application.Reached voters response) (forward : StorageContinues voters invocation arrived)
    (confirm : StorageContinues voters arrived checked) (serve : StorageContinues voters checked response.cluster)
    (peer : Peer) (applied : (arrived.nodes leader).committed ≤ response.applied peer) (machine : Machine α) (id : Nat) :
    let reply := replyFromReplica response machine peer id
    0 < reply.index ∧ (committedEntries invocation.commits).length ≤ reply.index ∧
      ∃ point, ReadPoint voters invocation point response.cluster reply.index ∧
        reply.agreesWith machine (committedEntries point.commits) .read := by
  have arrives := (forward.committed_entries_grow atInvocation).length_le
  have atArrival := forward.reached atInvocation
  have floor := round.covers_invocation atArrival
  have positive := Nat.lt_of_lt_of_le (round.positive_index atArrival) applied
  obtain ⟨point, inInterval, value⟩ := round.read_point_from_invocation atInvocation atResponse forward confirm serve
    peer applied machine.initial machine.apply
  exact ⟨positive, Nat.le_trans arrives (Nat.le_trans floor applied), point, inInterval, congrArg Result.value value⟩

end QuorumKit.Raft.History.Client
