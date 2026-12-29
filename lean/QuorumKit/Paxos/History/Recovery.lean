import QuorumKit.Paxos.History.Checkpoint
import QuorumKit.Paxos.Native

/-!
# Where did A's vote go?

With five desks, A alone can record a fee if the next leader needs
all five promises. Deliver A's promise after A saves a checkpoint. The
reply can still carry the vote. What matters is the cut at send time.
See Howard, Malkhi and Spiegelman, *Flexible Paxos*, §3.
-/

namespace QuorumKit.Paxos.History

variable {α σ : Type} {group : Configuration} {state : State α} {b : Ballot}

/-- The proof records every vote in the promise. Only the cut and the
votes above it travel to the next leader. -/
def offers (rows : Replies α) (copies : Peer → Checkpoint σ) (b : Ballot) : List (Offer α) :=
  rows.map fun (peer, full) => (trim (copies peer) full).offer peer b

namespace offers

variable {rows : Replies α} {copies : Peer → Checkpoint σ} {s : Slot}

theorem includes {row : Offer α} {table : List (Offer α)} (member : row ∈ table) :
    row.cut ≤ Offer.greatest table := by
  exact List.le_max?_getD_of_mem (List.mem_map_of_mem member)

/-- A missing source can stall the transfer. Every positive maximum
names at least one source in the frozen table. -/
theorem source {table : List (Offer α)} (needed : 0 < Offer.greatest table) :
    ∃ row ∈ table, row.cut = Offer.greatest table := by
  apply (List.mem_map (f := Offer.cut)).mp
  unfold Offer.greatest greatestCut at needed ⊢
  cases found : (table.map Offer.cut).max? with
  | none => simp [found] at needed
  | some _ => exact List.max?_mem found

/-- The host sends the cuts in table order. If the local copy is behind,
the returned index names the first copy that closes every reported slot.
This works for both count quorums and named voting sets. -/
theorem checkpoint_source (table : List (Offer α)) (here : UInt64) (cuts : Array UInt64)
    (same : cuts.toList.map UInt64.toNat = table.map Offer.cut) (small : cuts.size ≤ 64)
    (localCut : here.toNat < 2^63) (remote : Offer.greatest table < 2^63) :
    let i := (Native.checkpointSource here cuts).toNat
    if Offer.greatest table ≤ here.toNat then i = table.length
    else ∃ h : i < table.length, table[i].cut = Offer.greatest table ∧
      ∀ j (earlier : j < i), (table[j]'(Nat.lt_trans earlier h)).cut ≠ Offer.greatest table := by
  have count : cuts.size = table.length := by
    simpa using congrArg List.length same

  have fits : cuts.size < UInt64.size := Nat.lt_of_le_of_lt small (by decide)
  have greatest : greatestCut (table.map Offer.cut) = Offer.greatest table := rfl
  simp only [Native.checkpointSource, same, greatest, Nat.not_le_of_lt localCut,
    Nat.not_le_of_lt remote, or_self, ↓reduceIte]
  split
  · rw [UInt64.toNat_ofNat_of_lt' fits, count]
  · rename_i missing
    have positive := Nat.lt_of_le_of_lt (Nat.zero_le _) (Nat.lt_of_not_ge missing)
    obtain ⟨row, member, best⟩ := source positive (table := table)
    have present : Offer.greatest table ∈ table.map Offer.cut := List.mem_map.mpr ⟨row, member, best⟩

    have found := List.idxOf_lt_length_of_mem present
    simp only [List.idxOf, List.findIdx_map, List.length_map] at found ⊢
    rw [count] at fits
    simp only [Nat.toUInt64, UInt64.toNat_ofNat_of_lt' (Nat.lt_trans found fits)]
    exact ⟨found, by simpa [Function.comp_def] using (List.findIdx_eq found).mp rfl⟩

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
value in the commands that produced the checkpoint. -/
theorem intersect (run : Reached group state) {i : Nat} {v : Vote α}
    (chosen : run.execution.Chosen (i + 1) v) (higher : v.ballot < b)
    (enough : group.prepareCount ≤ group.count (rows.map Prod.fst))
    (sent : state.Genuine b rows)
    (saved : ∀ p ∈ rows.map Prod.fst, Published group state update initial (copies p)) :
    ∃ row ∈ offers rows copies b, (i + 1, v) ∈ (state.logs row.peer).votes ∧
      ((i + 1 ≤ row.cut ∧ ∃ known commands, Delivery group state known commands ∧
        copies row.peer = ⟨commands.length, commands.foldl update initial⟩ ∧ commands[i]? = some v.value) ∨
       (row.cut < i + 1 ∧ ∃ w, row.suffix.accepted (i + 1) = some w ∧ v.ballot ≤ w.ballot ∧ w.ballot < b)) := by
  obtain ⟨voters, quorum, voted⟩ := chosen
  obtain ⟨p, asked, member⟩ := Configuration.intersect run.valid enough quorum
  obtain ⟨⟨peer, full⟩, present, rfl⟩ := List.mem_map.mp asked
  have vote := voted _ member
  refine ⟨(trim (copies peer) full).offer peer b, List.mem_map.mpr ⟨(peer, full), present, rfl⟩, vote, ?_⟩
  by_cases closed : i + 1 ≤ (copies peer).cut
  · obtain ⟨known, commands, applied, same⟩ := saved peer asked
    have inside : i < commands.length := by
      rw [same] at closed
      exact closed
    have atSlot := List.getElem?_eq_getElem inside
    obtain ⟨_, decision⟩ := (applied.sound run).2 i commands[i] atSlot
    have equal : commands[i] = v.value := run.execution.agreement decision ⟨voters, quorum, voted⟩
    exact Or.inl ⟨closed, known, commands, applied, same, equal ▸ atSlot⟩

  have live := Nat.lt_of_not_ge closed
  have report := (run.recorded peer).report (sent (peer, full) present)
  obtain ⟨w, found, lower⟩ := report.covers _ _ vote higher
  refine Or.inr ⟨live, w, ?_, lower, (report.origin _ _ found).2⟩
  simpa [Compact.offer, trim, Acceptor.afterCut, live] using found

end offers
end QuorumKit.Paxos.History
