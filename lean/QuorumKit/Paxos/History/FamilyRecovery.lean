import QuorumKit.Paxos.History.Families
import QuorumKit.Paxos.History.Recovery

/-!
# Can E forget the vote that links BE to DEF?

BE chose Alice at slot one. E saved the list and erased the vote. A new
proposer hears from DEF. Before proposing Bob, the proposer has to install
Alice's receipt. Above E's cut, the same replies work in the full log.
See *Flexible Paxos*, §4.3 and *Paxos Made Moderately Complex*, §4.2.
-/

namespace QuorumKit.Paxos.History.Family

variable {α σ : Type} {group : Families} {owner : Ballot → Peer} {logs next : Disks α}
  {update : σ → α → σ} {initial : σ} {copy other : Checkpoint σ}

/-- A checkpoint includes the application results of a consecutive chosen prefix. -/
def Printed (group : Families) (logs : Disks α) (update : σ → α → σ) (initial : σ)
    (copy : Checkpoint σ) : Prop :=
  ∃ commands : List α, copy = ⟨commands.length, commands.foldl update initial⟩ ∧
    ∀ i value, commands[i]? = some value → ∃ b, Chosen group logs (i + 1) ⟨b, value⟩

theorem Printed.keep (printed : Printed group logs update initial copy)
    (more : ∀ p, (logs p).votes ⊆ (next p).votes) : Printed group next update initial copy := by
  obtain ⟨commands, same, applied⟩ := printed
  refine ⟨commands, same, ?_⟩
  intro i value atSlot
  obtain ⟨b, voters, enough, saved⟩ := applied i value atSlot
  exact ⟨b, voters, enough, fun p member => more p (saved p member)⟩

/-- The leader may have promised before another voter took a checkpoint.
Project the cuts that came with the replies. The current cuts play no role. -/
theorem selected {rows : Replies α} {copies : Peer → Checkpoint σ} {s cut : Slot} {v : Vote α} {fresh : α}
    (sent : ∀ row ∈ rows, (v.ballot, row.2) ∈ (logs row.1).promises)
    (installed : Offer.greatest (offers rows copies v.ballot) ≤ cut) (live : cut < s)
    (issued : group.propose v.ballot (Offer.project (offers rows copies v.ballot) s) fresh = some v) :
    Selected group logs s v := by
  rw [offers.project (Nat.lt_of_le_of_lt installed live)] at issued
  refine ⟨_, fresh, ?_, issued⟩
  intro r member
  obtain ⟨row, present, rfl⟩ := List.mem_map.mp member
  exact ⟨row.2, sent row present, rfl⟩

variable [DecidableEq α]

theorem Printed.same_cut (run : Run group owner logs) (first : Printed group logs update initial copy)
    (second : Printed group logs update initial other) (equal : copy.cut = other.cut) : copy = other := by
  obtain ⟨left, rfl, a⟩ := first
  obtain ⟨right, rfl, b⟩ := second
  have same : left = right := by
    apply List.ext_getElem equal
    intro i inside fits
    obtain ⟨_, one⟩ := a i left[i] (List.getElem?_eq_getElem inside)
    obtain ⟨_, two⟩ := b i right[i] (List.getElem?_eq_getElem fits)
    exact run.agreement one two
  rw [same]

/-- The host sees only `disk`. The proof keeps a full notebook for each
peer. A crash between saves leaves both sides of this relation alone. -/
structure Mirrors (group : Families) (owner : Ballot → Peer) (update : σ → α → σ) (initial : σ)
    (disk : Peer → Compact α σ) (logs : Disks α) : Prop where
  run : Run group owner logs
  image : ∀ p, disk p = trim (disk p).checkpoint (logs p).disk
  printed : ∀ p, Printed group logs update initial (disk p).checkpoint

namespace Mirrors

variable {disk : Peer → Compact α σ} {peer : Peer} {image : Compact α σ}

def write (disk : Peer → Compact α σ) (peer : Peer) (image : Compact α σ) : Peer → Compact α σ :=
  fun p => if p = peer then image else disk p

/-- Until the first cut the physical disks still hold every positive slot. -/
theorem start (history : Run group owner logs) (update : σ → α → σ) (initial : σ) :
    Mirrors group owner update initial (fun p => trim ⟨0, initial⟩ (logs p).disk) logs :=
  ⟨history, fun _ => rfl, fun _ => ⟨[], rfl, by simp⟩⟩

variable (prior : Mirrors group owner update initial disk logs)
include prior

theorem install (peer : Peer) (applied : Printed group logs update initial copy) :
    Mirrors group owner update initial (write disk peer ((disk peer).install copy)) logs := by
  refine ⟨prior.run, ?_, ?_⟩
  · intro p
    by_cases same : p = peer
    · subst p
      simp only [write, ↓reduceIte]
      rw [prior.image peer, trim.install]
      rfl
    · simpa [write, same] using prior.image p
  · intro p
    by_cases same : p = peer
    · subst p
      simp only [write, ↓reduceIte, Compact.install]
      split
      · exact applied
      · exact prior.printed peer
    · simpa [write, same] using prior.printed p

private theorem extend {after : Local α}
    (history : Run group owner (save logs peer after))
    (more : (logs peer).votes ⊆ after.votes)
    (same : image = trim (disk peer).checkpoint after.disk) :
    Mirrors group owner update initial (write disk peer image) (save logs peer after) := by
  refine ⟨history, ?_, ?_⟩
  · intro p
    by_cases here : p = peer
    · subst p
      simp [write, save, same, trim]
    · simpa [write, save, here] using prior.image p
  · intro p
    have old : (write disk peer image p).checkpoint = (disk p).checkpoint := by
      by_cases here : p = peer <;> simp [write, here, same, trim]
    rw [old]
    apply (prior.printed p).keep
    intro voter
    by_cases here : voter = peer <;> simp [save, here, more]

/-- The full promise remembers the old disk. A later cut at this voter
cannot erase the proof's copy of the reply. -/
theorem promise {b : Ballot} (member : peer ∈ group.peers) (saved : (disk peer).prepare b = some image) :
    Mirrors group owner update initial (write disk peer image)
      (save logs peer { logs peer with
        disk := { (logs peer).disk with promised := b }
        promises := (b, (logs peer).disk) :: (logs peer).promises }) := by
  rw [prior.image peer, trim.prepare] at saved
  obtain ⟨full, legal, same⟩ := Option.map_eq_some_iff.mp saved
  obtain ⟨_, rfl⟩ := promise_keeps_vote legal
  exact prior.extend (.promise prior.run peer b _ member legal) (by simp) same.symm

/-- The owner uses `selected` above the greatest cut. Each other voter
copies an issue. Neither path can reopen a closed slot. -/
theorem vote {s : Slot} {v : Vote α} (member : peer ∈ group.peers)
    (sent : Issued owner logs s v ∨ (peer = owner v.ballot ∧ Selected group logs s v))
    (saved : (disk peer).accept s v = some image) :
    ∃ full, Mirrors group owner update initial (write disk peer image)
      (save logs peer { logs peer with disk := full, votes := (s, v) :: (logs peer).votes }) := by
  rw [prior.image peer] at saved
  rcases Nat.lt_or_ge (disk peer).checkpoint.cut s with live | closed
  · rw [trim.accept _ _ _ live] at saved
    obtain ⟨full, legal, same⟩ := Option.map_eq_some_iff.mp saved
    exact ⟨full, prior.extend (.vote prior.run peer s v full member sent legal)
      (fun _ h => List.mem_cons_of_mem _ h) same.symm⟩
  · rw [trim.closed _ _ _ closed] at saved
    contradiction

/-- At the owner, wait for the greatest cut and propose from the live
suffixes. The vote rule itself checks the local promise and slot. -/
theorem issue {s : Slot} {v : Vote α} {rows : Replies α} {copies : Peer → Checkpoint σ} {fresh : α}
    (member : peer ∈ group.peers) (own : peer = owner v.ballot)
    (sent : ∀ row ∈ rows, (v.ballot, row.2) ∈ (logs row.1).promises)
    (installed : Offer.greatest (offers rows copies v.ballot) ≤ (disk peer).checkpoint.cut)
    (proposed : group.propose v.ballot (Offer.project (offers rows copies v.ballot) s) fresh = some v)
    (saved : (disk peer).accept s v = some image) :
    ∃ full, Mirrors group owner update initial (write disk peer image)
      (save logs peer { logs peer with disk := full, votes := (s, v) :: (logs peer).votes }) := by
  have live : (disk peer).checkpoint.cut < s := by
    unfold Compact.accept at saved
    split at saved
    · assumption
    · contradiction
  exact prior.vote member (.inr ⟨own, selected sent installed live proposed⟩) saved

end Mirrors
end QuorumKit.Paxos.History.Family
