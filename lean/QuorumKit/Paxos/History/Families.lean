import QuorumKit.Paxos.Families
import QuorumKit.Paxos.History.Agreement

/-!
# Can the next proposer miss Alice's column?

B and E save Alice. The next proposer hears from DEF. E's promise is
the one link between those two ballots. Look for that link in `protects`.
The rest of the proof follows the same votes as the count rule.
-/

namespace QuorumKit.Paxos.History.Family

abbrev Disks (α : Type) := Peer → Local α

variable {α : Type} {group : Families} {owner : Ballot → Peer} {logs : Disks α}
  {s : Slot} {p q : Vote α}

def save (logs : Disks α) (peer : Peer) (image : Local α) : Disks α :=
  fun voter => if voter = peer then image else logs voter

def Issued (owner : Ballot → Peer) (logs : Disks α) (s : Slot) (p : Vote α) : Prop :=
  (s, p) ∈ (logs (owner p.ballot)).votes

def Selected (group : Families) (logs : Disks α) (s : Slot) (p : Vote α) : Prop :=
  ∃ replies fresh, (∀ r ∈ replies, Reported logs s p.ballot r) ∧
    group.propose p.ballot replies fresh = some p

def Chosen (group : Families) (logs : Disks α) (s : Slot) (p : Vote α) : Prop :=
  ∃ votes, group.covers group.accepts votes = true ∧
    ∀ peer ∈ votes, (s, p) ∈ (logs peer).votes

variable [DecidableEq α]

/-- Record only successful saves. Restarts and lost replies leave the disks
alone. A promise can reach its owner at any later step. An accept can reach
a follower once its owner has voted. See Flexible Paxos, §§3 and 4.3. -/
inductive Run (group : Families) (owner : Ballot → Peer) : Disks α → Prop where
  | start (valid : group.valid = true) : Run group owner (fun _ => {})
  | promise {logs : Disks α} (prior : Run group owner logs) (peer : Peer) (b : Ballot)
      (disk : Acceptor α) (member : peer ∈ group.peers)
      (saved : (logs peer).disk.prepare b = some disk) :
      Run group owner (save logs peer
        { logs peer with disk, promises := (b, (logs peer).disk) :: (logs peer).promises })
  | vote {logs : Disks α} (prior : Run group owner logs) (peer : Peer) (s : Slot)
      (p : Vote α) (disk : Acceptor α) (member : peer ∈ group.peers)
      (sent : Issued owner logs s p ∨ (peer = owner p.ballot ∧ Selected group logs s p))
      (saved : (logs peer).disk.accept s p = some disk) :
      Run group owner (save logs peer { logs peer with disk, votes := (s, p) :: (logs peer).votes })

private structure Sound (group : Families) (owner : Ballot → Peer) (logs : Disks α) : Prop where
  valid : group.valid = true
  recorded : ∀ peer, Recorded (logs peer)
  source : ∀ peer s p, (s, p) ∈ (logs peer).votes → Issued owner logs s p ∧ Selected group logs s p

omit [DecidableEq α] in
private theorem Selected.keep {next : Disks α} (old : Selected group logs s p)
    (more : ∀ peer, (logs peer).promises ⊆ (next peer).promises) : Selected group next s p := by
  obtain ⟨replies, fresh, genuine, proposed⟩ := old
  refine ⟨replies, fresh, ?_, proposed⟩
  intro r present
  obtain ⟨image, sent, same⟩ := genuine r present
  exact ⟨image, more _ sent, same⟩

private theorem Run.sound (run : Run group owner logs) : Sound group owner logs := by
  induction run with
  | start valid => exact ⟨valid, fun _ => .empty, by simp⟩
  | @promise before prior peer b disk member saved ih =>
    refine ⟨ih.valid, ?_, ?_⟩
    · intro voter
      by_cases same : voter = peer
      · subst voter
        simpa [save] using Recorded.prepare (ih.recorded peer) saved
      · simpa [save, same] using ih.recorded voter
    · intro voter i v present
      have old : (i, v) ∈ (before voter).votes := by
        by_cases same : voter = peer <;> simpa [save, same] using present
      obtain ⟨issued, selected⟩ := ih.source voter i v old
      refine ⟨?_, selected.keep ?_⟩
      · by_cases same : owner v.ballot = peer <;> simpa [Issued, save, same] using issued
      · intro other
        by_cases same : other = peer <;> simp [save, same]
  | @vote before prior peer i v disk member sent saved ih =>
    refine ⟨ih.valid, ?_, ?_⟩
    · intro voter
      by_cases same : voter = peer
      · subst voter
        simpa [save] using Recorded.accept (ih.recorded peer) saved
      · simpa [save, same] using ih.recorded voter
    · intro voter slot value present
      -- An old vote and a copy of the owner's vote both have a
      -- witness in the previous history. Only a new issue needs one.
      have origin : (∃ peer, (slot, value) ∈ (before peer).votes) ∨
          (peer = owner value.ballot ∧ slot = i ∧ value = v ∧ Selected group before slot value) := by
        by_cases same : voter = peer
        · subst voter
          simp [save] at present
          rcases present with ⟨rfl, rfl⟩ | old
          · rcases sent with copied | ⟨own, selected⟩
            · exact .inl ⟨_, copied⟩
            · exact .inr ⟨own, rfl, rfl, selected⟩
          · exact .inl ⟨peer, old⟩
        · exact .inl ⟨voter, by simpa [save, same] using present⟩

      rcases origin with ⟨other, old⟩ | ⟨own, rfl, rfl, selected⟩
      · obtain ⟨issued, selected⟩ := ih.source other _ _ old
        refine ⟨?_, selected.keep ?_⟩
        · by_cases here : owner value.ballot = peer
          · simp [Issued, save, here] at issued ⊢
            exact Or.inr issued
          · simpa [Issued, save, here] using issued
        · intro voter
          by_cases here : voter = peer <;> simp [save, here]
      · refine ⟨by simp [Issued, save, own], selected.keep ?_⟩
        intro voter
        by_cases here : voter = peer <;> simp [save, here]

namespace Run

variable (run : Run group owner logs)
include run

theorem recorded (peer : Peer) : Recorded (logs peer) := run.sound.recorded peer

theorem vote_issued {peer : Peer} (vote : (s, p) ∈ (logs peer).votes) : Issued owner logs s p :=
  (run.sound.source peer s p vote).1

theorem chosen_issued (chosen : Chosen group logs s p) : Issued owner logs s p := by
  obtain ⟨peers, enough, saved⟩ := chosen
  obtain ⟨peer, present⟩ := Families.voter run.sound.valid enough
  exact run.vote_issued (saved peer present)

theorem protects (chosen : Chosen group logs s p) : Protected logs (Issued owner logs) s p where
  recorded := run.recorded
  source := fun _ _ saved => run.vote_issued saved
  unique := by
    intro q issued same
    have first := run.chosen_issued chosen
    unfold Issued at first issued
    rw [same] at first
    exact congrArg Vote.value ((run.recorded _).one_vote first issued same)
  overlap := by
    intro q issued _
    obtain ⟨peers, enough, voters⟩ := chosen
    obtain ⟨replies, fresh, authentic, proposed⟩ := (run.sound.source _ s q issued).2
    obtain ⟨prepared, value⟩ := Families.proposal_source proposed
    obtain ⟨peer, asked, voted⟩ := Families.intersect run.sound.valid prepared enough
    obtain ⟨r, present, rfl⟩ := List.mem_map.mp asked
    exact ⟨replies, fresh, authentic, ⟨r, present, voters _ voted⟩, value⟩

theorem agreement (first : Chosen group logs s p) (second : Chosen group logs s q) :
    p.value = q.value := by
  rcases UInt64.le_total p.ballot q.ballot with earlier | earlier
  · exact (run.protects first).preserves (run.chosen_issued second) earlier
  · exact ((run.protects second).preserves (run.chosen_issued first) earlier).symm

end Run

theorem learned_chosen {replies : List (Peer × Vote α)}
    (authentic : ∀ r ∈ replies, (s, r.2) ∈ (logs r.1).votes)
    (observed : group.learned p replies = true) : Chosen group logs s p :=
  ⟨supporters p replies, (Bool.and_eq_true_iff.mp observed).2, supporter_saved authentic⟩

end QuorumKit.Paxos.History.Family
