import QuorumKit.BPCon.History.Native

/-!
# Can the cashier change one byte of the receipt?

Use four sample fingerprints. A, B and D sign one body.
Move the signatures to another slot, then try a new roster in which
A and B have traded places. See which checks fail.
-/

namespace HistoryTests.Signed

open QuorumKit.BPCon QuorumKit.BPCon.Native

-- Reduce the entire key list and the byte fixture in the kernel.
set_option maxRecDepth 8192

private def key (n : UInt8) : ByteArray := ⟨Array.replicate 64 n⟩
private def keys := key 1 ++ key 2 ++ key 3 ++ key 4
private def moon : Drawing := ⟨"moon".toUTF8, 7, keys, 3⟩
private def name := "Steve".toUTF8 ++ ⟨#[0]⟩
private def abd : ByteArray := ⟨#[0, 1, 3]⟩

-- Spell out a 2b independently of Subject.body. The slot is 3. The
-- ballot is 258. The final zero belongs to the customer's command.
private def body := "QuorumKit/BPCon/2/voter/".toUTF8 ++ ⟨#[2, 4]⟩ ++ "moon".toUTF8 ++
  ⟨#[0, 0, 0, 0, 0, 0, 0, 7, 4]⟩ ++ keys ++
  ⟨#[0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 1, 2]⟩ ++ name

private def verify (d : Drawing) (voters : ByteArray) :=
  decision d.group d.configuration d.keys d.slot 258 name body voters

example : verify moon abd = true := by decide

-- A receipt with yesterday's domain cannot name a v2 drawing.
private def old := "QuorumKit/BPCon/1/voter/".toUTF8 ++ body.extract 24 body.size
example : decision moon.group 7 keys 3 258 name old abd = false := by decide
example : verify moon ⟨#[0, 1]⟩ = false := by decide
example : verify moon ⟨#[0, 1, 1, 3]⟩ = false := by decide
example : verify moon ⟨#[0, 1, 4]⟩ = false := by decide
example : verify moon ⟨#[1, 0, 3]⟩ = false := by decide
example : verify { moon with slot := 4 } abd = false := by decide
example : verify { moon with configuration := 8 } abd = false := by decide
example : verify { moon with group := "mars".toUTF8 } abd = false := by decide
example : verify { moon with keys := key 2 ++ key 1 ++ key 3 ++ key 4 } abd = false := by decide
example : decision moon.group 7 keys 3 258 "Steve".toUTF8 body abd = false := by decide
example : decision moon.group 7 keys 3 513 name body abd = false := by decide
example : (Subject.mk moon .approval 258 name).check body abd = false := by decide

-- An approval under the same keys gives the learner no vote.
private def approved : ByteArray := ⟨(Subject.mk moon .approval 258 name).body.toArray⟩
example : decision moon.group 7 keys 3 258 name approved abd = false := by decide

private def view : History.View moon.roster := ⟨by decide, (· == 1), by decide⟩

example {w : History.World ByteArray} {input : ByteArray → Prop}
    (run : History.Run view input w) (signed : History.Signatures moon view w body abd) :
    input name := by
  apply run.validity (v := ⟨258, name⟩)
  exact signed.learned (round := 258) (command := name) (by decide)

end HistoryTests.Signed
