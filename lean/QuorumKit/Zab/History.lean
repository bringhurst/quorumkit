import QuorumKit.Zab
import QuorumKit.Zab.History.Packet
import QuorumKit.Specification.ReplicatedLog

/-!
# Who saved the page before B printed Steve?

Remember every message that could reach a peer. Give a printer the
second COMMIT twice. It still needs the first before it can print.
Trace the printed values back to the primary's broadcasts and the
disks behind its last COMMIT.

See Zab, §§III–IV, local primary order and phase 3. Start with one
synchronized epoch. A peer can stop at any point.
-/

namespace QuorumKit.Zab.History

structure World (e : Epoch) (α : Type) where
  leader : Leader e α := {}
  copies : Peer → Follower e α := fun _ => {}
  proposals : List (Transaction α) := []
  replies : List Ack := []
  notices : List Zxid := []
  printed : Peer → List α := fun _ => []

variable {e : Epoch} {α : Type}

def World.save (w : World e α) (peer : Peer) (next : Follower e α) (reply : Ack) : World e α :=
  { w with
    copies := fun p => if p = peer then next else w.copies p
    replies := reply :: w.replies }

def World.print (w : World e α) (peer : Peer) (next : Follower e α) (value : α) : World e α :=
  { w with
    copies := fun p => if p = peer then next else w.copies p
    printed := fun p => if p = peer then w.printed p ++ [value] else w.printed p }

/-- Peers may receive any earlier send, in any order. Only a finished save
adds a reply to the network. This applies to the primary's own vote too. -/
inductive Run : World e α → Prop where
  | start (valid : e.valid) : Run {}
  | issue {w next tx} (prior : Run w) (value : α)
      (step : w.leader.propose value = some (next, tx)) :
      Run { w with leader := next, proposals := tx :: w.proposals }
  | save {w next reply} (prior : Run w) (peer : Peer) (tx : Transaction α)
      (sent : tx ∈ w.proposals)
      (step : (w.copies peer).accept peer e.primary tx = some (next, reply)) :
      Run (w.save peer next reply)
  | commit {w next id} (prior : Run w) (batch : List Ack)
      (heard : ∀ a ∈ batch, a ∈ w.replies)
      (step : w.leader.commit batch = some (next, id)) :
      Run { w with leader := next, notices := id :: w.notices }
  | deliver {w next value} (prior : Run w) (peer : Peer) (id : Zxid)
      (sent : id ∈ w.notices)
      (step : (w.copies peer).deliver e.primary id = some (next, value)) :
      Run (w.print peer next value)

private structure Sound (w : World e α) : Prop where
  issued : w.leader.committed ≤ w.leader.issued.length
  proposal : ∀ tx ∈ w.proposals, w.leader.issued[tx.id.counter - 1]? = some tx.value
  saved : ∀ p, (w.copies p).saved <+: w.leader.issued
  ack : ∀ a ∈ w.replies, a.id.counter ≤ (w.copies a.sender).saved.length
  notice : ∀ id ∈ w.notices, id.counter ≤ w.leader.committed
  printed : ∀ p, w.printed p = (w.copies p).saved.take (w.copies p).delivered
  applied : ∀ p, (w.copies p).delivered ≤ (w.copies p).saved.length
  ordered : ∀ p, (w.copies p).delivered ≤ w.leader.committed
  quorum : 0 < w.leader.committed → Foundation.hasMajority e.voters
    (fun p => decide (w.leader.committed ≤ (w.copies p).saved.length))

variable {w : World e α}

private theorem Sound.save (ok : Sound w) (peer : Peer) (tx : Transaction α) (sent : tx ∈ w.proposals)
    {next reply} (step : (w.copies peer).accept peer e.primary tx = some (next, reply)) :
    Sound (w.save peer next reply) := by
  unfold Follower.accept at step
  split at step <;> simp at step
  rename_i checked
  obtain ⟨_, _, _, _, id⟩ := checked
  obtain ⟨rfl, rfl⟩ := step

  have grows (p : Peer) : (w.copies p).saved.length ≤
      ((w.save peer { w.copies peer with saved := (w.copies peer).saved ++ [tx.value] }
        ⟨peer, tx.id⟩).copies p).saved.length := by
    by_cases same : p = peer <;> simp [World.save, same]

  constructor
  · exact ok.issued
  · exact ok.proposal
  · intro p
    by_cases same : p = peer
    · subst p
      simp only [World.save, ite_true]

      -- The counter selects the entry immediately after this disk's prefix.
      have atEnd := ok.proposal tx sent
      simp only [id, Nat.add_sub_cancel] at atEnd
      have prior := List.prefix_iff_eq_take.mp (ok.saved peer)
      have append := List.take_add_one (l := w.leader.issued) (i := (w.copies peer).saved.length)
      rw [atEnd, ← prior] at append
      rw [← show _ = (w.copies peer).saved ++ [tx.value] from append]
      exact List.take_prefix _ _
    · simpa [World.save, same] using ok.saved p
  · intro a member
    rcases List.mem_cons.mp member with rfl | old
    · simp [World.save, id]
    · exact Nat.le_trans (ok.ack a old) (grows a.sender)
  · exact ok.notice
  · intro p
    by_cases same : p = peer
    · subst p
      simpa [World.save, List.take_append_of_le_length (ok.applied peer)] using ok.printed peer
    · simpa [World.save, same] using ok.printed p
  · intro p
    by_cases same : p = peer
    · subst p
      simpa [World.save] using Nat.le_succ_of_le (ok.applied peer)
    · simpa [World.save, same] using ok.applied p
  · intro p
    by_cases same : p = peer <;> simp [World.save, same, ok.ordered]
  · intro positive
    apply Foundation.hasMajority_mono _ _ _ _ (ok.quorum positive)
    intro p before
    exact decide_eq_true (Nat.le_trans (of_decide_eq_true before) (grows p))

private theorem Sound.deliver (ok : Sound w) (peer : Peer) (id : Zxid) (sent : id ∈ w.notices)
    {next value} (step : (w.copies peer).deliver e.primary id = some (next, value)) :
    Sound (w.print peer next value) := by
  unfold Follower.deliver at step
  split at step <;> simp only [Option.map_eq_some_iff, Prod.mk.injEq, reduceCtorEq] at step
  rename_i checked
  obtain ⟨_, _, _, index⟩ := checked
  obtain ⟨value, atDisk, rfl, rfl⟩ := step

  -- The notice comes from the primary. The value comes from the local disk.
  have delivered := ok.notice id sent
  rw [index] at delivered

  constructor
  · exact ok.issued
  · exact ok.proposal
  · intro p
    by_cases same : p = peer <;> simp [World.print, same, ok.saved]
  · intro a member
    by_cases same : a.sender = peer <;> simpa [World.print, same] using ok.ack a member
  · exact ok.notice
  · intro p
    by_cases same : p = peer
    · subst p
      simp [World.print, index, List.take_add_one, atDisk, ok.printed]
    · simpa [World.print, same] using ok.printed p
  · intro p
    by_cases same : p = peer
    · subst p
      have fits := (List.getElem?_eq_some_iff.mp atDisk).choose
      simpa [World.print, index] using Nat.succ_le_of_lt fits
    · simpa [World.print, same] using ok.applied p
  · intro p
    by_cases same : p = peer
    · simpa [World.print, same, index] using delivered
    · simpa [World.print, same] using ok.ordered p
  · intro positive
    apply Foundation.hasMajority_mono _ _ _ _ (ok.quorum positive)
    intro p before
    by_cases same : p = peer <;> simpa [World.print, same] using before

private theorem Run.sound (run : Run w) : Sound w := by
  induction run with
  | start => constructor <;> simp
  | issue _ value step ih =>
    dsimp only [Leader.propose] at step
    split at step <;> simp at step
    obtain ⟨rfl, rfl⟩ := step

    refine ⟨?_, ?_, fun p => List.prefix_append_of_prefix (ih.saved p), ih.ack, ih.notice,
      ih.printed, ih.applied, ih.ordered, ih.quorum⟩
    · simpa using Nat.le_succ_of_le ih.issued

    intro item member
    rcases List.mem_cons.mp member with rfl | earlier
    · simp
    · have sent := ih.proposal item earlier
      have fits := (List.getElem?_eq_some_iff.mp sent).choose
      exact (List.getElem?_append_left fits).trans sent
  | save _ peer tx sent step ih => exact ih.save peer tx sent step
  | commit _ batch heard step ih =>
    dsimp only [Leader.commit] at step
    split at step <;> simp at step
    rename_i checked
    obtain ⟨_, _, pending, majority⟩ := checked
    obtain ⟨rfl, rfl⟩ := step

    refine ⟨pending, ih.proposal, ih.saved, ih.ack, ?_, ih.printed, ih.applied,
      fun p => Nat.le_succ_of_le (ih.ordered p), ?_⟩
    · intro z member
      rcases List.mem_cons.mp member with rfl | old
      · exact Nat.le_refl _
      · exact Nat.le_succ_of_le (ih.notice z old)
    · intro _
      -- Each counted ACK came from a completed append at this voter.
      apply Foundation.hasMajority_mono _ _ _ _ majority
      intro p reply
      exact decide_eq_true (ih.ack _ (heard _ (List.contains_iff_mem.mp reply)))
  | deliver _ peer id sent step ih => exact ih.deliver peer id sent step

/-- Every committed position names an issued transaction. -/
theorem Run.committed_length (run : Run w) :
    (w.leader.issued.take w.leader.committed).length = w.leader.committed := by
  rw [List.length_take, Nat.min_eq_left run.sound.issued]

/-- The last COMMIT has a majority of disks with the entire prefix.
A voter may have saved more proposals since sending its ACK. -/
theorem Run.durable (run : Run w) (positive : 0 < w.leader.committed) :
    ∃ voters : Peer → Bool, Foundation.hasMajority e.voters voters ∧
      ∀ p, voters p → w.leader.issued.take w.leader.committed <+: (w.copies p).saved := by
  refine ⟨_, run.sound.quorum positive, ?_⟩
  intro p covers
  exact List.prefix_of_prefix_length_le (List.take_prefix _ _) (run.sound.saved p)
    (Nat.le_trans (List.length_take_le _ _) (of_decide_eq_true covers))

/-- Compare the values returned by `deliver` with the primary's committed list. -/
theorem Run.local_order (run : Run w) (peer : Peer) :
    w.printed peer <+: w.leader.issued.take w.leader.committed := by
  rw [run.sound.printed peer]
  have printed := (List.take_prefix (w.copies peer).delivered _).trans (run.sound.saved peer)

  apply List.prefix_of_prefix_length_le printed (List.take_prefix _ _)
  rw [List.length_take (l := w.leader.issued)]
  exact Nat.le_min.mpr ⟨Nat.le_trans (List.length_take_le _ _) (run.sound.ordered peer), printed.length_le⟩

/-- Two printers agree at every position they both reached. -/
theorem Run.prefix_agreement (run : Run w) (peers : List Peer) :
    Specification.PrefixAgreement (peers.map w.printed) := by
  intro a first b second
  obtain ⟨p, _, rfl⟩ := List.mem_map.mp first
  obtain ⟨q, _, rfl⟩ := List.mem_map.mp second

  rcases Nat.le_total (w.printed p).length (w.printed q).length with left | right
  · exact .inl (List.prefix_of_prefix_length_le (run.local_order p) (run.local_order q) left)
  · exact .inr (List.prefix_of_prefix_length_le (run.local_order q) (run.local_order p) right)

end QuorumKit.Zab.History
