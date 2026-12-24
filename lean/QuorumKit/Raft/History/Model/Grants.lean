import QuorumKit.Raft.History.Model

/-!
# Durable grants

A voter has one vote in a term. When it moves to a later term the disk
can hold a different vote, and an old reply can still be in flight.
The grant history keeps track of those earlier votes. Counting a reply
uses the campaign's voter list. Recording the grant and comparing it
with earlier grants need no voter list.
-/

namespace QuorumKit.Raft.History.GrantHistory

/-- An old grant can outlive the vote on disk by surviving into a later term. -/
def Holds (state : State) (grant : Grant) : Prop :=
  grant.term < state.term ∨ (grant.term = state.term ∧ state.votedFor = some grant.candidate)

def Consistent (grants : List Grant) : Prop :=
  ∀ a ∈ grants, ∀ b ∈ grants, a.voter = b.voter → a.term = b.term → a.candidate = b.candidate

def Supported (grants : List Grant) (campaign : Campaign) : Prop :=
  ∀ voter ∈ campaign.votes, (⟨voter, campaign.term, campaign.candidate⟩ : Grant) ∈ grants

/-- A disk update keeps old grants valid by preserving the term and vote
or moving to a later term. -/
theorem holds_later {old next : State} {g : Grant} (held : Holds old g)
    (monotone : old.term ≤ next.term)
    (keeps : ∀ c, old.term = next.term → old.votedFor = some c → next.votedFor = some c) :
    Holds next g := by
  -- There are two ways to account for a grant. Either its term has passed or the voter
  -- still remembers its choice.
  rcases held with past | ⟨term, vote⟩
  · exact Or.inl (UInt64.lt_of_lt_of_le past monotone)
  · by_cases same : old.term = next.term
    · exact Or.inr ⟨term.trans same, keeps _ same vote⟩
    · exact Or.inl (term ▸ UInt64.lt_of_le_of_ne monotone same)

/-- Compare a new grant with every older grant from the same voter and term.
They must all agree with the one vote on disk. -/
theorem merge_grant {grants : List Grant} {g : Grant} {disk : Peer → State}
    (consistent : Consistent grants) (held : ∀ a ∈ grants, Holds (disk a.voter) a)
    (term : g.term = (disk g.voter).term) (vote : (disk g.voter).votedFor = some g.candidate) :
    Consistent (g :: grants) := by
  have agrees : ∀ a ∈ grants, a.voter = g.voter → a.term = g.term → a.candidate = g.candidate := by
    intro a member voter same
    have h := held a member
    rw [voter] at h
    rcases h with past | ⟨_, other⟩
    · rw [same, term] at past
      exact (UInt64.lt_irrefl _ past).elim
    · exact Option.some.inj (other.symm.trans vote)

  intro a am b bm voter same
  simp only [List.mem_cons] at am bm
  rcases am with rfl | am <;> rcases bm with rfl | bm
  · rfl
  · exact (agrees b bm voter.symm same.symm).symm
  · exact agrees a am voter same
  · exact consistent a am b bm voter same

theorem supported_cons {grants c} (g : Grant) (known : Supported grants c) :
    Supported (g :: grants) c := fun voter member => List.mem_cons_of_mem g (known voter member)

/-- A reply can add only its sender's vote. The campaign rule checks its
term. The destination of the message ties the grant to this candidate. -/
theorem record_supported {configuration grants c g} (known : Supported grants c)
    (received : g ∈ grants) (owner : c.candidate = g.candidate) :
    (recordGrant configuration c ⟨g.voter, g.term, g.term, true⟩).candidate = c.candidate ∧
      Supported grants (recordGrant configuration c ⟨g.voter, g.term, g.term, true⟩) := by
  unfold recordGrant
  split
  · rename_i counts
    refine ⟨rfl, ?_⟩
    intro voter member
    rcases List.mem_cons.mp member with rfl | old
    · cases g
      simp_all
    · exact known voter old
  · exact ⟨rfl, known⟩

/-- Once two campaigns count the same voter in a term, the grant history
identifies their common candidate. The caller finds the shared voter. -/
theorem same_candidate {grants : List Grant} (consistent : Consistent grants) {a b : Campaign}
    (first : Supported grants a) (second : Supported grants b) (sameTerm : a.term = b.term)
    (voter : Peer) (firstVote : a.votes.contains voter = true) (secondVote : b.votes.contains voter = true) :
    a.candidate = b.candidate :=
  consistent _ (first voter (List.contains_iff_mem.mp firstVote)) _
    (second voter (List.contains_iff_mem.mp secondVote)) rfl sameTerm

end QuorumKit.Raft.History.GrantHistory
