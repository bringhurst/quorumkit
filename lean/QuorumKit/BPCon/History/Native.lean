import QuorumKit.BPCon.Native
import QuorumKit.BPCon.History.Consensus

/-!
# Can Bo use Ada's signatures in the next drawing?

Let the cashier choose the group, fingerprints, ballot and name it claims
A signed. If those bytes also pass our check for this drawing, every
field must agree. Use that fact to turn a list of signatures into the
votes the learner needs in *Byzantizing Paxos by Refinement*, §6.1.
-/

namespace QuorumKit.BPCon.History

open Native Native.Subject

private theorem length (n x : Nat) : (bytes n x).length = n := by
  induction n generalizing x <;> simp_all [bytes]

private theorem sameNumber {n x y : Nat} (a : x < 256 ^ n) (b : y < 256 ^ n)
    (same : bytes n x = bytes n y) : x = y := by
  induction n generalizing x y with
  | zero =>
    simp at a b
    omega
  | succ n ih =>
    rw [Nat.pow_succ] at a b
    rw [bytes, bytes] at same
    obtain ⟨high, low⟩ := List.append_inj' same rfl
    have upper := ih (x := x / 256) (y := y / 256) (by omega) (by omega) high
    have lower := congrArg UInt8.toNat (List.cons.inj low).1
    change x % 256 = y % 256 at lower
    omega

private theorem word {x y : UInt64} {xs ys : List UInt8}
    (same : bytes 8 x.toNat ++ xs = bytes 8 y.toNat ++ ys) : x = y ∧ xs = ys := by
  obtain ⟨head, tail⟩ := List.append_inj same (by rw [length, length])
  exact ⟨UInt64.toNat_inj.mp (sameNumber x.toNat_lt y.toNat_lt head), tail⟩

private theorem small {x y : Nat} (a : x ≤ 255) (b : y ≤ 255)
    (same : UInt8.ofNat x = UInt8.ofNat y) : x = y := by
  have eq := congrArg UInt8.toNat same
  change x % 256 = y % 256 at eq
  omega

private theorem field {a b : ByteArray} {xs ys : List UInt8} (size : a.size = b.size)
    (same : a.data.toList ++ xs = b.data.toList ++ ys) : a = b ∧ xs = ys := by
  obtain ⟨head, tail⟩ := List.append_inj same (by simpa using size)
  exact ⟨ByteArray.ext (Array.toList_inj.mp head), tail⟩

/-- Every signed message fixes the drawing, kind and ballot. -/
theorem sameMessage {a b : Drawing} {i j : UInt8} {x y : UInt64} {xs ys : List UInt8}
    (left : a.valid = true) (right : b.valid = true)
    (same : a.message i x xs = b.message j y ys) : a = b ∧ i = j ∧ x = y ∧ xs = ys := by
  simp only [Drawing.valid, Bool.and_eq_true, decide_eq_true_eq] at left right
  obtain ⟨⟨_, ga, ka, na, _⟩, _⟩ := left
  obtain ⟨⟨_, gb, kb, nb, _⟩, _⟩ := right
  simp only [Drawing.message, List.append_assoc, List.append_cancel_left_eq, List.cons_append,
    List.nil_append, List.cons.injEq] at same
  obtain ⟨code, size, rest⟩ := same

  obtain ⟨group, rest⟩ := field (small ga gb size) rest
  obtain ⟨configuration, rest⟩ := word rest
  obtain ⟨count, rest⟩ := List.cons.inj rest
  have equal := small (by omega) (by omega) count
  have width := congrArg (Drawing.fingerprintBytes * ·) equal
  obtain ⟨keys, rest⟩ := field (ka.trans (width.trans kb.symm)) rest
  obtain ⟨slot, rest⟩ := word rest
  refine ⟨?_, code, word rest⟩
  cases a
  cases b
  simp_all

/-- One signed body has one reading. Even the order of the fingerprints matters. -/
theorem sameSubject {a b : Subject} (left : a.valid = true) (right : b.valid = true)
    (same : a.body = b.body) : a = b := by
  obtain ⟨drawing, code, round, command⟩ := sameMessage (Bool.and_eq_true_iff.mp left).1
    (Bool.and_eq_true_iff.mp right).1 same
  have stage : a.stage = b.stage := by
    cases x : a.stage <;> cases y : b.stage <;> simp [x, y, kind] at code ⊢
  have name := ByteArray.ext (Array.toList_inj.mp command)
  cases a
  cases b
  simp_all

/-- The length field fixes where the next ballot starts, even when a
name is empty or contains a run of zeros. -/
theorem sameEntries {xs ys : List (Choice ByteArray)} (left : ∀ x ∈ xs, Answer.fits x)
    (right : ∀ y ∈ ys, Answer.fits y) (same : Answer.encode xs = Answer.encode ys) : xs = ys := by
  induction xs generalizing ys with
  | nil => cases ys <;> simp [Answer.encode, bytes] at *
  | cons x xs ih =>
    cases ys with
    | nil => simp [Answer.encode, bytes] at same
    | cons y ys =>
      obtain ⟨_, bx, nx⟩ := left x List.mem_cons_self
      obtain ⟨_, by', ny⟩ := right y List.mem_cons_self
      simp only [Answer.encode, List.append_assoc] at same
      obtain ⟨high, rest⟩ := List.append_inj same (by rw [length, length])
      have ballot := sameNumber bx by' high
      obtain ⟨size, rest⟩ := List.append_inj rest (by rw [length, length])
      have count := sameNumber (n := 2) (x := x.name.size) (y := y.name.size)
        (by omega) (by omega) size
      obtain ⟨name, rest⟩ := field count rest
      have tail := ih (fun v h => left v (List.mem_cons_of_mem _ h))
        (fun v h => right v (List.mem_cons_of_mem _ h)) rest
      cases x
      cases y
      simp_all

variable {d : Drawing} {view : View d.roster} {w : World ByteArray}
  {payload signers : ByteArray} {round : UInt64} {command : ByteArray}

/-- The signature library and the host establish a fact about bytes.
The host binds fingerprints to key pairs and checks both signatures.
An honest voter can sign in several drawings. In this drawing the owner
saves before signing. A faulty voter may sign anything. -/
def Signatures (d : Drawing) (view : View d.roster) (w : World ByteArray)
    (payload signers : ByteArray) : Prop :=
  ∀ p ∈ signers.data.toList, view.faulty p.toNat = false →
    ∃ (s : Subject) (sender : UInt8), s.valid = true ∧
      s.body ++ [sender] = payload.data.toList ++ [p] ∧
      (s.drawing = d → s.choice ∈ (w.books sender.toNat).sent s.stage)

/-- Each signature by an honest voter traces back to the exact save
for this message kind, ballot and command. -/
theorem Signatures.authentic {stage : Stage} (signed : Signatures d view w payload signers)
    (checked : (Subject.mk d stage round command).check payload signers = true) :
    view.Authentic w.books ((Subject.mk d stage round command).statements signers) := by
  simp only [check, Bool.and_eq_true, decide_eq_true_eq] at checked
  obtain ⟨⟨⟨valid, bytes⟩, _⟩, _⟩ := checked
  intro row member honest
  obtain ⟨p, listed, rfl⟩ := List.mem_map.mp member
  obtain ⟨s, sender, legal, same, saved⟩ := signed p listed honest
  obtain ⟨body, last⟩ := List.append_inj' same rfl
  obtain rfl := (List.cons.inj last).1
  obtain rfl := sameSubject legal valid (body.trans bytes.symm)
  exact saved rfl

/-- The native learner can pass this exact choice to `Run.validity`
and compare it with a later receipt using `Run.agreement`. -/
theorem Signatures.learned (signed : Signatures d view w payload signers)
    (checked : decision d.group d.configuration d.keys d.slot round command payload signers = true) :
    Learned view w ⟨round.toNat, command⟩ := by
  let s := Subject.mk d .vote round command
  change s.check payload signers = true at checked
  exact ⟨s.statements signers, signed.authentic checked, (Bool.and_eq_true_iff.mp checked).2⟩

end QuorumKit.BPCon.History
