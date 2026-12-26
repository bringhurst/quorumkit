import QuorumKit.Paxos.History.Steps
import QuorumKit.Paxos.Native

/-!
# Does B's second page count as another promise?

C needs two promises. It counts its own promise and B's first page.
Every later page from B belongs to that row. Once C has both complete
images, each slot sees the same two voters. See Lamport, *Paxos Made
Simple*, §§2.2 and 3.
-/

namespace QuorumKit.Paxos.History

variable {size prepares accepts : UInt64}

/-- Numbering the voters from zero gives each a distinct name. The
native check can test intersection without building the list. -/
theorem valid_group (size prepares accepts : UInt64) :
    (Native.group size prepares accepts).valid = Native.valid size prepares accepts := by
  have unique : ((List.range size.toNat).map UInt64.ofNat).Nodup := by
    apply List.pairwise_map.mpr
    refine List.Pairwise.imp_of_mem ?_ List.nodup_range
    intro a b left right different same

    have fits : ∀ i ∈ List.range size.toNat, i < UInt64.size := fun i member =>
      Nat.lt_trans (List.mem_range.mp member) size.toNat_lt

    apply different
    simpa only [UInt64.toNat_ofNat_of_lt' (fits a left), UInt64.toNat_ofNat_of_lt' (fits b right)]
      using congrArg UInt64.toNat same

  simp [Native.group, Configuration.valid, unique, Native.valid]

/-- The host visits the rows in its table. The quorum rule visits the
members in the group. Each list counts the same set of voters once. -/
theorem count_rows {group : Configuration} {peers : List Peer} (valid : group.valid = true)
    (distinct : peers.Nodup) (members : peers ⊆ group.peers) : group.count peers = peers.length := by
  have unique : group.peers.Nodup := of_decide_eq_true (Bool.and_eq_true_iff.mp valid).1
  rw [Configuration.count, List.countP_eq_length_filter]

  apply Nat.le_antisymm
  · apply (List.filter_sublist.nodup unique).length_le_of_subset
    exact fun _ member => List.contains_iff_mem.mp (List.mem_filter.mp member).2
  · apply distinct.length_le_of_subset
    exact fun _ member => List.mem_filter.mpr ⟨members member, List.contains_iff_mem.mpr member⟩

/-- A table with one row per member fits in the native counter. The
first page that fills it fixes the set of voters for this prepare. -/
theorem prepare_full_iff {peers : List Peer}
    (valid : (Native.group size prepares accepts).valid = true) (distinct : peers.Nodup)
    (members : peers ⊆ (Native.group size prepares accepts).peers) :
    Native.prepareFull size prepares accepts peers.length.toUInt64 = true ↔ peers.length = prepares.toNat := by
  have small : peers.length ≤ size.toNat := by
    simpa [Native.group] using distinct.length_le_of_subset members
  have fits := Nat.lt_of_le_of_lt small size.toNat_lt

  rw [valid_group] at valid
  rw [Native.prepareFull, valid, Bool.true_and, beq_iff_eq, ← UInt64.toNat_inj, UInt64.toNat_ofNat_of_lt' fits]

open State

variable {α : Type} [DecidableEq α] {state : State α} {rows : Replies α} {b : Ballot}

/-- Only the first page reserves a row. The host authenticates each
sender and assembles the rest of its reply before taking this step.
The count also meets the premise of `offers.intersect` after a cut. -/
theorem freeze_prepare (run : Reached (Native.group size prepares accepts) state)
    (waiting : state.phase (owner (Native.group size prepares accepts) b) = .waiting b)
    (distinct : (rows.map Prod.fst).Nodup)
    (own : owner (Native.group size prepares accepts) b ∈ rows.map Prod.fst)
    (sent : state.Genuine b rows)
    (full : Native.prepareFull size prepares accepts rows.length.toUInt64 = true) :
    let group := Native.group size prepares accepts
    Step group state (state.enter (owner group b) (.leading b rows)) ∧
      group.count (rows.map Prod.fst) = group.prepareCount := by
  let group := Native.group size prepares accepts
  have members : rows.map Prod.fst ⊆ group.peers := by
    intro peer member
    obtain ⟨row, present, rfl⟩ := List.mem_map.mp member
    exact run.promise_member (sent row present)

  have enough := prepare_full_iff run.valid distinct members
  rw [List.length_map] at enough
  have filled : rows.length = group.prepareCount := enough.mp full

  refine ⟨.freeze b rows waiting distinct filled own sent, ?_⟩
  rw [count_rows run.valid distinct members, List.length_map, filled]

end QuorumKit.Paxos.History
