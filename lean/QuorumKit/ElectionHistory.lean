import QuorumKit.ElectionHistory.Acknowledgment

/-!
# Cluster history proofs

Read `Model.lean` for the executable steps, `ElectionSafety.lean` for
one winner per term, `Provenance.lean` for the source of a command, and
`Leadership.lean` for the election behind each command write. Then read
`WriteIndexes.lean` for why one term and index name one original write.
`Acknowledgment.lean` connects positive append replies to disk writes.
-/
