import QuorumKit.Paxos.Native

/-!
# Can B vote twice by sending two replies?

B answers twice and E answers once. The host sets bit 1 twice and bit
4 once. Both the count rule and the grid should see exactly B and E.
See Lamport, *Paxos Made Simple*, §2.3 and Howard, Malkhi and Spiegelman,
*Flexible Paxos*, §4.3.
-/

namespace QuorumKit.Paxos.History

/-- Model the host's `mask |= 1 << peer` with the newest reply first.
The host checks each sender before using its number as a shift. -/
def replyMask : List Peer → UInt64
  | [] => 0
  | peer :: rest => replyMask rest ||| ((1 : UInt64) <<< peer)

variable {voters : List Peer} {peer : Peer}

private theorem bit (small : ∀ p ∈ voters, p.toNat < 64) (fits : peer.toNat < 64) :
    (replyMask voters).toNat.testBit peer.toNat = true ↔ peer ∈ voters := by
  induction voters with
  | nil => simp [replyMask]
  | cons p rest ih =>
    have low := small p List.mem_cons_self
    have tail := ih (fun x h => small x (List.mem_cons_of_mem p h))

    simp only [replyMask, UInt64.toNat_or, Nat.testBit_or, UInt64.toNat_shiftLeft,
      Nat.mod_eq_of_lt low, UInt64.toNat_one, Nat.shiftLeft_eq, Nat.one_mul,
      Nat.testBit_mod_two_pow, fits, decide_true, Bool.true_and, Nat.testBit_two_pow,
      Bool.or_eq_true, tail, decide_eq_true_eq, UInt64.toNat_inj, List.mem_cons]
    exact or_comm.trans (or_congr eq_comm Iff.rfl)

/-- Lean shifts a UInt64 by the low six bits of the shift count.
Every voter needs its own bit, so check the full peer number first. -/
theorem roster_fits {n : Nat} (small : n ≤ 64) (peer : Peer)
    (member : peer ∈ (List.range n).map UInt64.ofNat) : peer.toNat < 64 := by
  obtain ⟨i, found, rfl⟩ := List.mem_map.mp member
  have low := Nat.lt_of_lt_of_le (List.mem_range.mp found) small
  rwa [UInt64.toNat_ofNat_of_lt' (Nat.lt_trans low (by decide : 64 < UInt64.size))]

private theorem marked (word : UInt64) (fits : peer.toNat < 64) :
    (word &&& ((1 : UInt64) <<< peer) != 0) = true ↔ word.toNat.testBit peer.toNat = true := by
  rw [bne_iff_ne, Ne, ← UInt64.toNat_inj, Nat.eq_iff_testBit_eq]
  simp only [UInt64.toNat_and, UInt64.toNat_shiftLeft, Nat.mod_eq_of_lt fits,
    UInt64.toNat_one, Nat.shiftLeft_eq, Nat.one_mul, UInt64.toNat_zero, Nat.zero_testBit,
    Nat.testBit_and, Nat.testBit_mod_two_pow, Nat.testBit_two_pow]

  simp [fits]

/-- Looking up any name in the decoded mask gives the same answer as
looking through all the replies, including names outside the roster. -/
private theorem contains_mask {peers : List Peer} (fits : ∀ p ∈ peers, p.toNat < 64)
    (members : voters ⊆ peers) :
    (peers.filter fun p => replyMask voters &&& ((1 : UInt64) <<< p) != 0).contains =
      voters.contains := by
  funext p
  rw [Bool.eq_iff_iff, List.contains_iff_mem, List.mem_filter, List.contains_iff_mem]
  by_cases member : p ∈ peers
  · have small := fun q h => fits q (members h)
    rw [marked _ (fits p member), bit small (fits p member), and_iff_right member]
  · exact ⟨fun h => (member h.1).elim, fun h => (member (members h)).elim⟩

/-- A repeated reply or a change in arrival order leaves the count alone. -/
theorem count_mask {c : Configuration} (fits : ∀ p ∈ c.peers, p.toNat < 64)
    (members : voters ⊆ c.peers) :
    c.count (c.peers.filter fun p => replyMask voters &&& ((1 : UInt64) <<< p) != 0) = c.count voters := by
  simp only [Configuration.count, contains_mask fits members]

variable {α : Type} [DecidableEq α] {proposal : Vote α} {answers : List (Peer × Vote α)}

/-- The learner can put the matching proposal back on every reply. -/
theorem supporters_same (v : Vote α) (peers : List Peer) : supporters v (peers.map (·, v)) = peers := by
  simp [supporters, List.filterMap_map, Function.comp_def]

/-- In direct Paxos the host matches replies to a live proposal in
one slot. A reply at that ballot and slot names the owner's command. -/
theorem learned_mask {size prepares accepts : UInt64} (small : size.toNat ≤ 64)
    (positive : proposal.ballot ≠ 0)
    (members : supporters proposal answers ⊆ (Native.group size prepares accepts).peers) :
    Native.chosen size prepares accepts (replyMask (supporters proposal answers)) =
      learned (Native.group size prepares accepts) proposal answers := by
  simp only [Native.chosen, learned, Configuration.hasAcceptQuorum,
    count_mask (roster_fits small) members, bne_iff_ne.mpr positive, Bool.true_and]

/-- A grid tests each named set separately. Every peer it looks up
belongs to the roster, even when a reply comes from another floor. -/
theorem covers_mask {group : Families} (sets : List UInt64) (members : voters ⊆ group.peers) :
    group.covers sets (group.members (replyMask voters)) = group.covers sets voters := by
  have fits : ∀ p ∈ group.peers, p.toNat < 64 := roster_fits (Nat.min_le_right _ _)

  simp only [Families.covers, Families.members, contains_mask fits members]

theorem family_prepared_mask (policy : Families.Checked) (members : voters ⊆ policy.group.peers) :
    Native.Family.prepared policy (replyMask voters) = policy.group.covers policy.group.prepares voters :=
  covers_mask _ members

theorem family_learned_mask (policy : Families.Checked) (positive : proposal.ballot ≠ 0)
    (members : supporters proposal answers ⊆ policy.group.peers) :
    Native.Family.learned policy (replyMask (supporters proposal answers)) =
      policy.group.learned proposal answers := by
  simp only [Native.Family.learned, Families.learned, policy.valid, bne_iff_ne.mpr positive,
    Bool.true_and, covers_mask _ members]

end QuorumKit.Paxos.History
