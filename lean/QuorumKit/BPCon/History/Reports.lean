import QuorumKit.BPCon.History.Native

/-!
# Can a signed promise become a vote?

A reports one vote for Steve. C reports one approval for Steve. The
lists of names and ballot numbers match. Try reading A's page as C's,
then try passing it to a learner. Each use needs a different signature.

Check the transferable evidence for 1c and 2b in Lamport, *Byzantizing
Paxos by Refinement*, §§5 and 6.1. An honest key can sign any of the
three kinds of message. Only its owner knows the disk behind the bytes.
-/

namespace QuorumKit.BPCon.History

open Native

private theorem legal {a : Answer} (valid : a.valid = true) :
    a.drawing.valid = true ∧ a.row.peer < 256 ∧ a.row.ballot < UInt64.size ∧
      ∀ v ∈ a.entries, Answer.fits v := by
  simp only [Answer.valid, Bool.and_eq_true, decide_eq_true_eq] at valid
  obtain ⟨⟨⟨drawing, peer, _, ballot, _⟩, entries⟩, _⟩ := valid
  refine ⟨drawing, ?_, ballot, entries⟩
  simp only [Drawing.valid, Bool.and_eq_true, decide_eq_true_eq] at drawing
  obtain ⟨⟨_, _, _, size, _⟩, _⟩ := drawing
  exact Nat.lt_trans peer (Nat.lt_of_le_of_lt size (by decide))

theorem sameColumns {x y : Option (Choice ByteArray)} {xs ys : List (Choice ByteArray)}
    (flag : x.isSome.toUInt8 = y.isSome.toUInt8)
    (entries : x.toList ++ xs = y.toList ++ ys) : x = y ∧ xs = ys := by
  cases x <;> cases y <;> simp_all [Bool.toUInt8]

/-- The flag separates the vote from the approvals. The voter number
comes after the last entry, just as it does on a vote. -/
theorem sameAnswer {a b : Answer} (left : a.valid = true) (right : b.valid = true)
    (same : a.body ++ [UInt8.ofNat a.row.peer] = b.body ++ [UInt8.ofNat b.row.peer]) : a = b := by
  obtain ⟨da, pa, ba, ea⟩ := legal left
  obtain ⟨db, pb, bb, eb⟩ := legal right
  obtain ⟨body, voter⟩ := List.append_inj' same rfl
  have peer := congrArg UInt8.toNat (List.cons.inj voter).1
  change a.row.peer % 256 = b.row.peer % 256 at peer
  rw [Nat.mod_eq_of_lt pa, Nat.mod_eq_of_lt pb] at peer

  obtain ⟨drawing, _, round, fields⟩ := sameMessage da db body
  have ballot := congrArg UInt64.toNat round
  change a.row.ballot % UInt64.size = b.row.ballot % UInt64.size at ballot
  rw [Nat.mod_eq_of_lt ba, Nat.mod_eq_of_lt bb] at ballot
  obtain ⟨flag, items⟩ := List.cons.inj fields
  obtain ⟨vote, approvals⟩ := sameColumns flag (sameEntries ea eb items)

  cases a with
  | mk _ r =>
    cases b with
    | mk _ s =>
      cases r
      cases s
      simp_all

private theorem differentKinds {a : Answer} {s : Subject} (page : a.valid = true)
    (statement : s.valid = true) : a.body ≠ s.body := by
  intro same
  have code := (sameMessage (legal page).1 (Bool.and_eq_true_iff.mp statement).1 same).2.1
  cases h : s.stage <;> simp [h, Subject.kind] at code

variable {d : Drawing} {view : View d.roster} {w : World ByteArray}

/-- The signature library authenticates a string of bytes. The host
uses this key only for BPCon. In this drawing an honest signer must
save each statement before signing it. -/
inductive Signed (d : Drawing) (w : World ByteArray) : List UInt8 → Prop where
  | report (a : Answer) (valid : a.valid = true)
      (saved : a.drawing = d → a.row ∈ (w.books a.row.peer).reports) :
      Signed d w (a.body ++ [UInt8.ofNat a.row.peer])
  | statement (s : Subject) (sender : UInt8) (valid : s.valid = true)
      (saved : s.drawing = d → s.choice ∈ (w.books sender.toNat).sent s.stage) :
      Signed d w (s.body ++ [sender])

/-- A receipt or a set of approvals can use keys that also sign reports. -/
theorem signatures {s : Subject} {payload signers : ByteArray} (valid : s.valid = true)
    (same : s.body = payload.data.toList)
    (signed : ∀ p ∈ signers.data.toList, view.faulty p.toNat = false →
      Signed d w (payload.data.toList ++ [p])) : Signatures d view w payload signers := by
  intro p listed honest
  specialize signed p listed honest
  generalize eq : payload.data.toList ++ [p] = text at signed
  cases signed with
  | report a page _ =>
    have body := (List.append_inj' eq rfl).1
    exact False.elim (differentKinds page valid (same.trans body).symm)
  | statement t sender legal saved => exact ⟨t, sender, legal, rfl, saved⟩

/-- Forward the exact body and the signature for each page in a 1c.
False statements from faulty signers need no entry in the honest books. -/
def Pages (view : View d.roster) (w : World ByteArray) (proof : Justification ByteArray) : Prop :=
  ∀ row ∈ proof.reports, ∃ payload, (Answer.mk d row).check payload = true ∧
    (view.faulty row.peer = false → Signed d w (payload.data.toList ++ [UInt8.ofNat row.peer]))

theorem Pages.reports {proof : Justification ByteArray} (checked : Pages view w proof) :
    view.Reports w proof := by
  intro row member honest
  obtain ⟨payload, passed, signed⟩ := checked row member
  obtain ⟨valid, body⟩ := Bool.and_eq_true_iff.mp passed
  have bytes := of_decide_eq_true body
  specialize signed honest
  generalize eq : payload.data.toList ++ [UInt8.ofNat row.peer] = text at signed
  cases signed with
  | report a page saved =>
    rw [← bytes] at eq
    obtain rfl := sameAnswer valid page eq
    exact saved rfl
  | statement s sender statement _ =>
    exact False.elim (differentKinds valid statement (bytes.trans (List.append_inj' eq rfl).1))

/-- Anyone may relay the pages. An honest recipient checks the customer,
the signatures and the rule for carrying a name to this ballot. -/
theorem permit {input : ByteArray → Prop} {r : Permission ByteArray}
    (customer : input r.choice.name)
    (pages : Pages view w r.proof)
    (checked : r.proof.check d.roster r.choice.ballot r.choice.name = true) :
    Step view input w { w with cleared := r :: w.cleared } :=
  .permit r customer pages.reports checked

end QuorumKit.BPCon.History
