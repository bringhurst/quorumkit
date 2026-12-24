import QuorumKit.Raft.History.Log.MergePrefix
import QuorumKit.Raft.History.Model.LogTransitions

/-!
# Prefixes in an accepted append

A batch names the previous index and a slice of the sender's log.
When equal terms identify equal prefixes, an accepted batch covers
that part of the sender's log. A replacement takes its entries from
that log. An already matching batch leaves the receiver's log alone.
-/

namespace QuorumKit.Raft.History

def BatchSource (append : Append) (entries : List Entry) : Prop :=
  termAt Entry.term (commandLog entries) append.request.prevIndex = some append.request.prevTerm ∧
    ∃ count, append.request.entries = (entries.drop append.request.prevIndex).take count

private theorem boundary_within {append : Append} {entries : List Entry}
    (boundary : termAt Entry.term (commandLog entries) append.request.prevIndex = some append.request.prevTerm) :
    append.request.prevIndex ≤ entries.length := by
  cases prev : append.request.prevIndex with
  | zero => simp
  | succ offset =>
    simp [prev, termAt, commandLog, Option.map_eq_some_iff] at boundary
    obtain ⟨_, atIndex, _⟩ := boundary
    exact Nat.succ_le_of_lt (List.getElem?_eq_some_iff.mp atIndex).choose

theorem BatchSource.covers_index {append entries} (source : BatchSource append entries) :
    append.through ≤ entries.length := by
  obtain ⟨boundary, _, batch⟩ := source
  have fits := boundary_within boundary
  simp [Append.through, batch, List.length_take]
  omega

/-- Term matches at the same offset identify the full prefix through
that offset. A cluster history must establish this for the two logs. -/
def TermPrefixesAgree (a b : List Entry) : Prop :=
  ∀ (offset : Nat) x y, a[offset]? = some x → b[offset]? = some y → x.term = y.term →
    x = y ∧ a.take (offset + 1) = b.take (offset + 1)

/-- Index zero names an empty prefix. For a positive index, the log
lookup selects the record at the preceding offset. -/
theorem TermPrefixesAgree.through {a b : List Entry} (agree : TermPrefixesAgree a b)
    (prev : Nat) (term : UInt64)
    (xa : termAt Entry.term (commandLog a) prev = some term)
    (yb : termAt Entry.term (commandLog b) prev = some term) : a.take prev = b.take prev := by
  cases prev with
  | zero => rfl
  | succ offset =>
    simp [termAt, commandLog, Option.map_eq_some_iff] at xa yb
    obtain ⟨x, xAt, xTerm⟩ := xa
    obtain ⟨y, yAt, yTerm⟩ := yb
    exact (agree offset x y xAt yAt (xTerm.trans yTerm.symm)).2

structure AcceptedBatch (old written sender : List Entry) (through : Nat) : Prop where
  origin : written = old ∨ written <+: sender
  covered : sender.take through <+: written
  keeps : ∀ common : List Entry, common <+: old → (common <+: sender ∨ sender <+: common) → common <+: written

/-- Keep the history argument separate from the receiver edit. The
caller can use the sender's log at send time after it leaves the disk. -/
theorem Node.accepted_batch {node : Node} {append : Append} {edit : AppendEdit} {sender : List Entry}
    (source : BatchSource append sender) (agree : TermPrefixesAgree node.entries sender)
    (planned : (node.planReceive append).2 = some edit) :
    AcceptedBatch node.entries (node.receiveAppend append).entries sender append.through := by
  -- Recover the batch at the sender, then inspect the merge at the receiver. We want the
  -- same prefix on both sides of the wire.
  obtain ⟨senderPrev, count, batch⟩ := source
  have merged := Node.receiveAppend_merges_entries planned
  simp only [appendLog] at merged
  split at merged
  · rename_i receiverPrev
    have common := agree.through append.request.prevIndex append.request.prevTerm receiverPrev senderPrev
    have shared : TermsIdentify Entry.term node.entries sender :=
      fun offset x y xa yb term => (agree offset x y xa yb term).1
    simp only [Option.map_eq_some_iff] at merged
    obtain ⟨entries, edited, result⟩ := merged
    change mergeAfter Entry.term append.request.prevIndex node.committed node.entries append.request.entries = some entries at edited
    rw [batch] at edited
    have same : entries = (node.receiveAppend append).entries := congrArg LogView.entries result
    obtain ⟨origin, covered⟩ := mergeAfter_from_one Entry.term _ _ count node.entries sender entries common shared edited
    refine ⟨same ▸ origin, ?_, ?_⟩
    · rw [← same]
      simpa [Append.through, batch] using covered
    · intro initial localHas senderHas
      rw [← same]
      exact mergeAfter_keeps_shared_prefix Entry.term _ _ _ (boundary_within senderPrev) common shared localHas senderHas edited
  · contradiction

end QuorumKit.Raft.History
