import QuorumKit.BPCon.Native.Records

/-!
# Which names can Ada take home?

Three approvals let a voter cast one vote. Ada still needs three
votes. Ask for the exact bytes the host authenticated. See Lamport,
*Byzantizing Paxos by Refinement*, §§5 and 6.1.
-/

namespace QuorumKit.BPCon.Native

/-- A learner needs 2b votes. The host checks the signatures on
`payload` followed by each corresponding byte of `signers`. -/
@[export quorumkit_lean_bpcon_decision]
def decision (group : ByteArray) (configuration : UInt64) (keys : ByteArray) (slot round : UInt64)
    (command payload signers : ByteArray) : Bool :=
  let drawing : Drawing := ⟨group, configuration, keys, slot⟩
  (Subject.mk drawing .vote round command).check payload signers

end QuorumKit.BPCon.Native
