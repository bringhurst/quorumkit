import QuorumKit.Raft.History.Membership.ChangingVoters.Safety

/-!
# A cluster with changing voters

Read the proofs in dependency order:

* `Model.lean`: Elections, configuration changes and cluster steps.
* `Votes.lean`: Trace requests and grants to disk.
* `Replication.lean`: Follow a live ballot from election through append replies.
* `Writes.lean`: Trace log entries and match indexes to their writers.
* `Commit.lean`: Find the majority that wrote each committed prefix.
* `Safety.lean`: Prove election safety and leader completeness. Compare committed prefixes.
-/
