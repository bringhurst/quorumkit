import QuorumKit.BPCon.History.Reports

/-!
# What does A remember about Steve?

A approved Shirley, then approved and voted for Steve. C only approved
Steve. Read each signed report before asking if A and C can help carry
Steve across a promise in ballot three.
-/

namespace HistoryTests.Reports

open QuorumKit.BPCon QuorumKit.BPCon.Native

set_option maxRecDepth 8192

private def key (n : UInt8) : ByteArray := ⟨Array.replicate 64 n⟩
private def keys := key 1 ++ key 2 ++ key 3 ++ key 4
private def moon : Drawing := ⟨"moon".toUTF8, 7, keys, 3⟩
private def name := "Steve".toUTF8 ++ ⟨#[0]⟩
private def steve : Choice ByteArray := ⟨2, name⟩
private def shirley : Choice ByteArray := ⟨1, "Shirley".toUTF8⟩
private def a : Report ByteArray := ⟨0, 3, some steve, [steve, shirley]⟩
private def b : Report ByteArray := ⟨1, 3, none, []⟩
private def c : Report ByteArray := ⟨2, 3, none, [steve]⟩

-- Spell out the bytes independently. Each ballot takes eight bytes.
-- The two bytes before a name give its length, including any zeros.
private def header := "QuorumKit/BPCon/2/voter/".toUTF8 ++ ⟨#[3, 4]⟩ ++ "moon".toUTF8 ++
  ⟨#[0, 0, 0, 0, 0, 0, 0, 7, 4]⟩ ++ keys ++
  ⟨#[0, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0, 0, 0, 0, 3]⟩
private def entry : ByteArray := ⟨#[0, 0, 0, 0, 0, 0, 0, 2, 0, 6]⟩ ++ name
private def page := header ++ ⟨#[1]⟩ ++ entry ++ entry ++
  ⟨#[0, 0, 0, 0, 0, 0, 0, 1, 0, 7]⟩ ++ "Shirley".toUTF8

example : (Answer.mk moon a).check page = true := by decide
example : (Answer.mk moon b).check (header ++ ⟨#[0]⟩) = true := by decide
example : (Answer.mk moon c).check (header ++ ⟨#[0]⟩ ++ entry) = true := by decide
example : (Answer.mk moon c).check (header ++ ⟨#[1]⟩ ++ entry) = false := by decide
example : (Answer.mk moon { a with approvals := [steve] }).check page = false := by decide
example : (Answer.mk moon { a with ballot := 4 }).check page = false := by decide
example : (Answer.mk { moon with slot := 4 } a).check page = false := by decide
example : (Answer.mk moon { a with peer := 256 }).valid = false := by decide
example : (Answer.mk moon { a with ballot := UInt64.size + 3 }).valid = false := by decide
example : (Answer.mk moon { a with approvals := [steve, steve] }).valid = false := by decide
example : (Answer.mk moon { a with vote := some ⟨0, name⟩ }).valid = false := by decide
example : (Answer.mk moon { a with approvals := [⟨3, name⟩] }).valid = false := by decide
-- Use different names so a repeated approval cannot hide a size bug.
private def names (n : Nat) : Answer :=
  let entries := (List.range n).reverse.map fun i => ⟨i + 1, ⟨#[UInt8.ofNat i]⟩⟩
  ⟨moon, ⟨0, 18, none, entries⟩⟩

example : (names 16).valid = true := by decide
example : (names 17).valid = false := by decide

private def view : History.View moon.roster := ⟨by decide, (· == 1), by decide⟩
private def request : Permission ByteArray := ⟨⟨3, name⟩, ⟨[a, b, c], some 2⟩⟩

-- A and C remember the approval. B can lie about every field.
example {w : History.World ByteArray} (signed : History.Pages view w request.proof) :
    History.Step view (· = name) w { w with cleared := request :: w.cleared } :=
  History.permit rfl signed (by decide)

end HistoryTests.Reports
