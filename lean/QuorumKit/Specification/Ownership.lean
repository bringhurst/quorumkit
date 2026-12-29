import QuorumKit.Specification.Storage

/-!
# Who can accept the next write?

Check the grants even on a quiet day. The old group might have stopped
while its successor is still waiting. A key can have no writer during
that gap. Any group that accepts a write needs the grant for that key
at the time of admission.
-/

namespace QuorumKit.Specification

structure Ownership {Key Writer : Type} (active admitted : Key → Writer → Prop) : Prop where
  exclusive : UniqueOwner active
  authorized : ∀ key writer, admitted key writer → active key writer

end QuorumKit.Specification
