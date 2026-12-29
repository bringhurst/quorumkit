import QuorumKit.BPCon.History.PCon.Steps

/-!
# What if a later coordinator heard only a permission?

A and B chose Steve in ballot one. The coordinator in ballot three cites
permission to vote for Steve in ballot two. Nobody voted in two.
Can that permission protect the decision? Follow it back one ballot.

See Lamport, *Byzantizing Paxos by Refinement*, §4, P3a and P3c.
The proof follows the permission even when there is no vote to follow.
-/

namespace QuorumKit.BPCon.History.PCon

variable {α : Type} {group : Group} {input : α → Prop} {sent : Sends α}
  {a b : Ballot} {p : Peer} {x y : α} {m : Message α}

/-- Further sends leave every earlier decision in the history. -/
theorem Chosen.keep {later : Sends α} (chosen : Chosen group sent a x) (more : sent ⊆ later) :
    Chosen group later a x := by
  obtain ⟨peers, quorum, votes⟩ := chosen
  exact ⟨peers, quorum, fun peer member => more (votes peer member)⟩

/-- Once a voter promises, no later send can add a vote below that ballot. -/
theorem Enabled.frozen (step : Enabled group input sent m)
    (promise : Message.promise p b ∈ sent) (earlier : a < b)
    (vote : Message.vote p a x ∈ m :: sent) : Message.vote p a x ∈ sent := by
  rcases List.mem_cons.mp vote with rfl | prior
  · cases step with
    | vote _ _ _ _ openBallot _ => exact False.elim (Nat.not_le.mpr earlier (openBallot b promise))
  · exact prior

namespace Run

variable (run : Run group input sent)
include run

/-- Look up the send and its view of the preceding ballots. In particular,
a promise in that view still accounts for every vote below its ballot. -/
private theorem original (member : m ∈ sent) :
    ∃ before : Sends α, before ⊆ sent ∧ Enabled group input before m ∧
      ∀ p b, Message.promise p b ∈ before → ∀ d < b, ∀ v,
        Message.vote p d v ∈ sent → Message.vote p d v ∈ before := by
  induction run with
  | start => simp at member
  | @send prior next _ step ih =>
    rcases List.mem_cons.mp member with rfl | old
    · exact ⟨prior, List.subset_cons_of_subset _ (List.Subset.refl _), step,
        fun _ _ promise _ lower _ => step.frozen promise lower⟩
    · obtain ⟨before, subset, enabled, fixed⟩ := ih old
      refine ⟨before, List.subset_cons_of_subset _ subset, enabled, ?_⟩
      intro peer ballot promise d lower v vote
      exact fixed peer ballot promise d lower v (step.frozen (subset promise) lower vote)

private theorem justified (permit : Message.permit b y ∈ sent) :
    input y ∧ ∃ peers, group.quorum peers ∧ Reason sent peers b y := by
  obtain ⟨before, subset, step, fixed⟩ := run.original permit
  cases step with
  | permit _ _ applicant peers enough answers reason =>
    refine ⟨applicant, peers, enough, ?_⟩
    cases reason with
    | empty none =>
      refine .empty ?_
      intro peer member d lower v vote
      exact none peer member d lower v (fixed peer b (answers peer member) d lower v vote)
    | earlier c lower prior limit =>
      refine .earlier c lower (subset prior) ?_
      intro peer member d lt v vote
      exact limit peer member d lt v (fixed peer b (answers peer member) d lt v vote)

/-- A quorum that chose a name shares a voter with every set of promises.
P3a would hide that vote. P3c either accounts for it at the cited ballot
or sends us to another permission between the vote and this ballot. -/
theorem safe {b : Ballot} (chosen : Chosen group sent a x) (permit : Message.permit b y ∈ sent)
    (lower : a < b) : x = y := by
  obtain ⟨_, peers, enough, reason⟩ := run.justified permit
  obtain ⟨voters, quorum, votes⟩ := chosen
  obtain ⟨peer, promised, voted⟩ := group.meet peers voters enough quorum
  cases reason with
  | empty none => exact False.elim (none peer promised a lower x (votes peer voted))
  | earlier c lt prior limit =>
    rcases limit peer promised a lower x (votes peer voted) with earlier | same
    · exact safe ⟨voters, quorum, votes⟩ prior earlier
    · exact same.2
termination_by b

private theorem issued (chosen : Chosen group sent b y) : Message.issue b y ∈ sent := by
  obtain ⟨peers, quorum, votes⟩ := chosen
  obtain ⟨peer, voted, _⟩ := group.meet peers peers quorum quorum
  obtain ⟨_, subset, step, _⟩ := run.original (votes peer voted)
  cases step with
  | vote _ _ _ instruction _ _ => exact subset instruction

private theorem cleared (issue : Message.issue b y ∈ sent) : Message.permit b y ∈ sent := by
  obtain ⟨_, subset, step, _⟩ := run.original issue
  cases step with
  | issue _ _ permit _ => exact subset permit

theorem unique (first : Message.issue b x ∈ sent) (second : Message.issue b y ∈ sent) : x = y := by
  induction run with
  | start => simp at first
  | send _ step ih =>
    rcases List.mem_cons.mp first with rfl | old
    · rcases List.mem_cons.mp second with same | prior
      · exact (Message.issue.inj same).2.symm
      · cases step with
        | issue _ _ _ unused => exact False.elim (unused y prior)
    · rcases List.mem_cons.mp second with rfl | prior
      · cases step with
        | issue _ _ _ unused => exact False.elim (unused x old)
      · exact ih old prior

theorem agreement (first : Chosen group sent a x) (second : Chosen group sent b y) : x = y := by
  rcases Nat.lt_trichotomy a b with lower | same | higher
  · exact run.safe first (run.cleared (run.issued second)) lower
  · subst b
    exact run.unique (run.issued first) (run.issued second)
  · exact (run.safe second (run.cleared (run.issued first)) higher).symm

theorem validity (chosen : Chosen group sent b y) : input y :=
  (run.justified (run.cleared (run.issued chosen))).1

end Run
end QuorumKit.BPCon.History.PCon
