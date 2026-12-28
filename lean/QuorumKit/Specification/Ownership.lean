import QuorumKit.Specification.Storage

/-!
# Who could have taken the next order?

Check the grants even on a quiet day. During a transfer the old group
may have stopped and the successor may still be waiting. Any accepted
write needs a grant for that key at the time of admission.
-/

namespace QuorumKit.Specification

structure Ownership {Key Writer : Type} (active admitted : Key → Writer → Prop) : Prop where
  exclusive : UniqueOwner active
  authorized : ∀ key writer, admitted key writer → active key writer

end QuorumKit.Specification
