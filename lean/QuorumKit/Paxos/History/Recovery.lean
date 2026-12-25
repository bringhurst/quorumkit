import QuorumKit.Paxos.History.Checkpoint
import QuorumKit.Paxos.Recovery

/-!
# Where did A's vote go?

In a five-door shop, A alone can choose Ada if the next cashier needs
all five promises. Deliver A's promise after A saves a checkpoint. The
reply can still carry the vote. What matters is the cut at send time.
See Howard, Malkhi and Spiegelman, *Flexible Paxos*, §3.
-/

namespace QuorumKit.Paxos.History

variable {α σ : Type} {group : Configuration} {state : State α} {b : Ballot}

/-- The proof records every vote in the promise. Only the cut and the
votes above it travel to the next cashier. -/
def offers (rows : Replies α) (copies : Peer → Checkpoint σ) (b : Ballot) : List (Offer α) :=
  rows.map fun (peer, full) => (trim (copies peer) full).offer peer b

namespace offers

variable {rows : Replies α} {copies : Peer → Checkpoint σ} {s : Slot}

theorem includes {row : Offer α} {table : List (Offer α)} (member : row ∈ table) :
    row.cut ≤ Offer.greatest table := by
  induction table with
  | nil => contradiction
  | cons head tail ih =>
    rcases List.mem_cons.mp member with rfl | later
    · exact Nat.le_max_left ..
    · exact Nat.le_trans (ih later) (Nat.le_max_right ..)

/-- A missing source can stall the transfer. Every positive maximum
names at least one source in the frozen table. -/
theorem source {table : List (Offer α)} (needed : 0 < Offer.greatest table) :
    ∃ row ∈ table, row.cut = Offer.greatest table := by
  induction table with
  | nil => simp [Offer.greatest] at needed
  | cons head tail ih =>
    simp only [Offer.greatest] at needed ⊢
    rcases Nat.le_total (Offer.greatest tail) head.cut with first | later
    · exact ⟨head, List.mem_cons_self, (Nat.max_eq_left first).symm⟩
    · rw [Nat.max_eq_right later] at needed ⊢
      obtain ⟨row, sent, highest⟩ := ih needed
      exact ⟨row, List.mem_cons_of_mem _ sent, highest⟩

theorem project (above : Offer.greatest (offers rows copies b) < s) :
    Offer.project (offers rows copies b) s = State.project rows b s := by
  unfold Offer.project offers State.project
  rw [List.map_map]
  apply List.map_congr_left
  intro row present
  have member : (trim (copies row.1) row.2).offer row.1 b ∈ offers rows copies b :=
    List.mem_map.mpr ⟨row, present, rfl⟩
  have live : (copies row.1).cut < s := Nat.lt_of_le_of_lt (includes member) above
  simp [Function.comp, Compact.offer, trim, Acceptor.afterCut, live]

/-- Every successful proposal uses exactly the values the full-log
leader would have seen. It also lies above the local checkpoint. -/
theorem selection {disk : Compact α σ} {fresh : α} {v : Vote α}
    (selected : disk.select group b (offers rows copies b) s fresh = some v) :
    disk.suffix.promised = b ∧ Offer.greatest (offers rows copies b) ≤ disk.checkpoint.cut ∧
    disk.checkpoint.cut < s ∧ propose group b (State.project rows b s) fresh = some v := by
  unfold Compact.select at selected
  split at selected
  · rename_i ready
    obtain ⟨active, installed, live⟩ := ready
    rw [project (Nat.lt_of_le_of_lt installed live)] at selected
    exact ⟨active, installed, live, selected⟩
  · contradiction

variable [DecidableEq α] {update : σ → α → σ} {initial : σ}

/-- The common peer has either closed this slot or reported a vote at
least as recent as the one that won. The cut case names the chosen
value in the orders that produced the checkpoint. -/
theorem intersect (run : Reached group state) {i : Nat} {v : Vote α}
    (chosen : run.execution.Chosen (i + 1) v) (higher : v.ballot < b)
    (enough : group.prepareCount ≤ group.count (rows.map Prod.fst))
    (sent : state.Genuine b rows)
    (saved : ∀ p ∈ rows.map Prod.fst, Published group state update initial (copies p)) :
    ∃ row ∈ offers rows copies b, (i + 1, v) ∈ (state.logs row.peer).votes ∧
      ((i + 1 ≤ row.cut ∧ ∃ known orders, Delivery group state known orders ∧
        copies row.peer = ⟨orders.length, orders.foldl update initial⟩ ∧ orders[i]? = some v.value) ∨
       (row.cut < i + 1 ∧ ∃ w, row.suffix.accepted (i + 1) = some w ∧ v.ballot ≤ w.ballot ∧ w.ballot < b)) := by
  obtain ⟨voters, quorum, voted⟩ := chosen
  obtain ⟨p, asked, member⟩ := Configuration.intersect run.valid enough quorum
  obtain ⟨⟨peer, full⟩, present, rfl⟩ := List.mem_map.mp asked
  have vote := voted _ member
  refine ⟨(trim (copies peer) full).offer peer b, List.mem_map.mpr ⟨(peer, full), present, rfl⟩, vote, ?_⟩
  by_cases closed : i + 1 ≤ (copies peer).cut
  · obtain ⟨known, orders, applied, same⟩ := saved peer asked
    have inside : i < orders.length := by
      rw [same] at closed
      exact closed
    have atSlot := List.getElem?_eq_getElem inside
    obtain ⟨_, decision⟩ := (applied.sound run).2 i orders[i] atSlot
    have equal : orders[i] = v.value := run.execution.agreement decision ⟨voters, quorum, voted⟩
    exact Or.inl ⟨closed, known, orders, applied, same, equal ▸ atSlot⟩

  have live := Nat.lt_of_not_ge closed
  have report := (run.recorded peer).report (sent (peer, full) present)
  obtain ⟨w, found, lower⟩ := report.covers _ _ vote higher
  refine Or.inr ⟨live, w, ?_, lower, (report.origin _ _ found).2⟩
  simpa [Compact.offer, trim, Acceptor.afterCut, live] using found

end offers
end QuorumKit.Paxos.History
