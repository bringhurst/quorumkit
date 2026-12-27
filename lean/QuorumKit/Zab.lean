import QuorumKit.Zab.Broadcast

/-!
# Zab

Follow two proposals through one synchronized epoch. A leader numbers
transactions, a follower saves them and the leader collects ACKs.
`QuorumKit.Zab.History` checks what the replicas can deliver.
-/
