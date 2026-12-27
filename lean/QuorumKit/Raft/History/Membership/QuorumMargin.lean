import QuorumKit.Raft.Native

/-!
# How many more voters can we lose?

C is down. A, B and D could form a majority of A, B, C and D. Take
away any one of them and the count falls short. During a change we
need a majority on each list. See the [Raft paper](https://raft.github.io/raft.pdf), §6.

The caller names the peers it expects to be available. We check the
vote counts assuming those peers can communicate and vote.
-/

namespace QuorumKit.Raft.History

private def survives (down : List UInt64) (peer : UInt64) : Bool :=
  !down.contains peer

/-- Each failure costs at most one available voter on a list with distinct IDs. -/
private theorem remaining (up down : List UInt64) (distinct : up.Nodup) :
    up.length - down.length ≤ up.countP (survives down) := by
  have lost : (up.filter down.contains).length ≤ down.length := by
    apply (distinct.sublist List.filter_sublist).length_le_of_subset
    intro peer member
    exact List.contains_iff_mem.mp (List.mem_filter.mp member).2

  have split : up.length = up.countP down.contains + up.countP (survives down) := by
    unfold survives
    simpa using List.length_eq_countP_add_countP (l := up) down.contains

  rw [← List.countP_eq_length_filter] at lost
  omega

/-- For the worst case, take the first `losses` available voters offline. -/
private theorem lose_first (up : List UInt64) (losses : Nat) :
    up.countP (survives (up.take losses)) ≤ up.length - losses := by
  let down := up.take losses
  have none : down.countP (survives down) = 0 := by
    simp [List.countP_eq_zero, survives]

  calc
    up.countP (survives down) = (down ++ up.drop losses).countP (survives down) := by
      rw [show down ++ up.drop losses = up from List.take_append_drop ..]
    _ ≤ (up.drop losses).length := by
      rw [List.countP_append, none, Nat.zero_add]
      exact List.countP_le_length
    _ = up.length - losses := List.length_drop

private theorem enough_iff (voters : List UInt64) (distinct : voters.Nodup)
    (available : UInt64 → Bool) (losses : Nat) :
    voters.length < 2 * (voters.countP available - losses) ↔
      ∀ down : List UInt64, down.length ≤ losses →
        Foundation.hasMajority voters (fun peer => survives down peer && available peer) = true := by
  let up := voters.filter available
  simp only [Foundation.hasMajority, decide_eq_true_eq, ← List.countP_filter,
    List.countP_eq_length_filter (p := available)]

  constructor
  · intro enough down size
    have left := remaining up down (distinct.sublist List.filter_sublist)
    unfold up at left
    omega
  · intro every
    have worst := every (up.take losses) (List.length_take_le ..)
    have left := lose_first up losses
    unfold up at worst left
    omega

/-- For a joint configuration we can lose the same peers on both sides.
A shortfall on either side gives an outage that breaks the joint quorum. -/
private theorem can_lose_iff (configuration : Configuration) (valid : validConfiguration configuration = true)
    (available : UInt64 → Bool) (losses : Nat) :
    canLose configuration available losses = true ↔
      ∀ down : List UInt64, down.length ≤ losses →
        hasQuorum configuration (fun peer => survives down peer && available peer) = true := by
  cases configuration with
  | stable voters =>
    have distinct : voters ≠ [] ∧ voters.Nodup := of_decide_eq_true valid
    unfold canLose
    rw [decide_eq_true_iff]
    exact enough_iff voters distinct.2 available losses
  | joint old new =>
    obtain ⟨first, second⟩ := Bool.and_eq_true_iff.mp valid
    have before : old ≠ [] ∧ old.Nodup := of_decide_eq_true first
    have after : new ≠ [] ∧ new.Nodup := of_decide_eq_true second
    simp only [canLose, hasQuorum, Bool.and_eq_true, decide_eq_true_eq, forall_and,
      enough_iff old before.2, enough_iff new after.2]

/-- The native call rejects invalid voter lists. An empty old list means
only the current list needs a majority. -/
theorem native_can_lose (voters oldVoters available : Array UInt64) (losses : UInt64) :
    let configuration := if oldVoters.isEmpty then Configuration.stable voters.toList
      else Configuration.joint oldVoters.toList voters.toList
    Native.canLose voters oldVoters available losses = true ↔
      validConfiguration configuration = true ∧
      ∀ down : List UInt64, down.length ≤ losses.toNat →
        hasQuorum configuration (fun peer => !down.contains peer && available.toList.contains peer) = true := by
  intro configuration
  change (validConfiguration configuration && canLose configuration available.toList.contains losses.toNat) = true ↔ _
  rw [Bool.and_eq_true]
  exact and_congr_right fun valid => can_lose_iff configuration valid _ _

end QuorumKit.Raft.History
