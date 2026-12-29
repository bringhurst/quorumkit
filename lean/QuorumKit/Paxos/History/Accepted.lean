import QuorumKit.Paxos.History.Delivery
import QuorumKit.Paxos.History.Families
import QuorumKit.Paxos.History.Mask

/-!
# Why can B leave the command out of its reply?

B tells the owner it accepted slot two at ballot three. The owner has
an empty command there. Could B have accepted a no-op? Trace both votes
back to the owner's disk. See Lamport, *Paxos Made Simple*, §§2.2–2.3.
-/

namespace QuorumKit.Paxos.History

variable {α : Type} [DecidableEq α] {s : Slot} {v : Vote α} {voters : List Peer}

/-- Every sender saved some command at this ballot and slot. The host
checks the group, sender, ballot and slot before setting the bit. -/
def Accepted (logs : Peer → Local α) (s : Slot) (b : Ballot) (voters : List Peer) : Prop :=
  ∀ p ∈ voters, ∃ value, (s, ⟨b, value⟩) ∈ (logs p).votes

private theorem answers {logs : Peer → Local α} {owner : Peer}
    (recorded : Recorded (logs owner)) (issued : (s, v) ∈ (logs owner).votes)
    (source : ∀ p value, (s, ⟨v.ballot, value⟩) ∈ (logs p).votes →
      (s, ⟨v.ballot, value⟩) ∈ (logs owner).votes)
    (sent : Accepted logs s v.ballot voters) :
    ∀ r ∈ voters.map (·, v), (s, r.2) ∈ (logs r.1).votes := by
  intro r member
  obtain ⟨p, present, rfl⟩ := List.mem_map.mp member
  obtain ⟨value, saved⟩ := sent p present

  -- The owner saved both the proposal and the vote behind this reply.
  have same := recorded.one_vote (source p value saved) issued rfl
  rw [same] at saved
  exact saved

/-- The count check lets the learner add the slot to its inbox. It
still needs every earlier slot before it can print the receipt. -/
theorem Delivery.hear_mask {size prepares accepts : UInt64} {state : State α} {inbox applied}
    (prior : Delivery (Native.group size prepares accepts) state inbox applied)
    (run : Reached (Native.group size prepares accepts) state) (small : size.toNat ≤ 64)
    (issued : state.Issued (Native.group size prepares accepts) s v)
    (members : voters ⊆ (Native.group size prepares accepts).peers)
    (sent : Accepted state.logs s v.ballot voters)
    (enough : Native.chosen size prepares accepts (replyMask voters) = true) :
    Delivery (Native.group size prepares accepts) state ((s, v) :: inbox) applied := by
  have recorded := run.recorded (State.owner (Native.group size prepares accepts) v.ballot)
  have saved := answers recorded issued (fun p _ h => run.execution.source p s _ h) sent

  refine .hear prior _ saved ?_
  rw [← learned_mask small (recorded.nonzero issued) (by rwa [supporters_same]), supporters_same]
  exact enough

/-- The same reply format also works when a column chooses the command. -/
theorem Family.Run.chosen_mask {owner : Ballot → Peer} {logs : Family.Disks α}
    (policy : Families.Checked) (run : Family.Run policy.group owner logs)
    (issued : Family.Issued owner logs s v) (members : voters ⊆ policy.group.peers)
    (sent : Accepted logs s v.ballot voters)
    (enough : Native.Family.learned policy (replyMask voters) = true) :
    Family.Chosen policy.group logs s v := by
  have recorded := run.recorded (owner v.ballot)
  have saved := answers recorded issued (fun _ _ h => run.vote_issued h) sent

  refine Family.learned_chosen saved ?_
  rw [← family_learned_mask policy (recorded.nonzero issued) (by rwa [supporters_same]), supporters_same]
  exact enough

end QuorumKit.Paxos.History
