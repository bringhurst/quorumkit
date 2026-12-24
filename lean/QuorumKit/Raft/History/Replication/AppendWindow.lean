import QuorumKit.Raft.Native
import QuorumKit.Raft.Window

/-!
# The append window used by the native driver

The driver has a list of terms starting just after its snapshot. It need
not copy that whole list for each request. It passes the suffix after
`max(snapshot index, min(commit index, previous index))` and the term at
that index. The keep count returned by Lean is relative to the suffix.
-/

namespace QuorumKit.Raft.Native

/-- The exported append decision is unchanged when the driver omits the
prefix through the earlier of the commit and previous indexes. Read the
base term from the same log used to find the suffix. If the request is
below the full log's base, the cut is zero and the request can fail the
same way as with the full log. -/
theorem append_window (state : ReplicaState) (term baseTerm baseIndex committed prevTerm prevIndex leaderCommit : UInt64)
    (localTerms incomingTerms : Array UInt64) (windowTerm : UInt64)
    (commitOnDisk : committed.toNat ≤ baseIndex.toNat + localTerms.size)
    (boundary : termAt id
      { baseIndex := baseIndex.toNat, baseTerm, entries := localTerms.toList, committed := committed.toNat }
      (max baseIndex.toNat (min committed.toNat prevIndex.toNat)) = some windowTerm) :
    let start := max baseIndex.toNat (min committed.toNat prevIndex.toNat)
    let cut := start - baseIndex.toNat
    let (next, edit) := append state term windowTerm (UInt64.ofNat start) committed prevTerm prevIndex leaderCommit
      (localTerms.toList.drop cut).toArray incomingTerms
    (next, edit.map (fun edit => { edit with log := { edit.log with keep := cut + edit.log.keep } })) =
      append state term baseTerm baseIndex committed prevTerm prevIndex leaderCommit localTerms incomingTerms := by
  let start := max baseIndex.toNat (min committed.toNat prevIndex.toNat)
  let cut := start - baseIndex.toNat
  have startIndex : baseIndex.toNat + cut = start := by
    have within := Nat.le_max_left baseIndex.toNat (min committed.toNat prevIndex.toNat)
    dsimp [cut]
    omega
  have fits : start < 2 ^ 64 := by
    have baseFits := baseIndex.toNat_lt
    have commitFits := committed.toNat_lt
    dsimp [start]
    omega

  -- An empty cut leaves the whole log available. For a positive cut, check that we can
  -- still inspect the request's previous entry.
  have within : cut = 0 ∨ baseIndex.toNat + cut ≤ prevIndex.toNat := by
    rw [startIndex]
    dsimp [cut, start]
    omega
  have length : cut ≤ localTerms.toList.length := by
    rw [Array.length_toList]
    dsimp [cut, start]
    omega
  have noWrap : (UInt64.ofNat (max baseIndex.toNat (min committed.toNat prevIndex.toNat))).toNat = start :=
    UInt64.toNat_ofNat_of_lt' fits
  simp only [append, noWrap]
  simpa only [logWindow, startIndex] using
    receiveAppend_window state term
      { baseIndex := baseIndex.toNat, baseTerm, entries := localTerms.toList, committed := committed.toNat }
      cut windowTerm
      { prevIndex := prevIndex.toNat, prevTerm, entries := incomingTerms.toList, leaderCommit := leaderCommit.toNat }
      within length (by simpa only [startIndex] using boundary)

end QuorumKit.Raft.Native
