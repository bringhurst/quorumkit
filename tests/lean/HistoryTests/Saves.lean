import QuorumKit.BPCon.History.Save

/-!
# Did C's approval survive lunch?

A, B and C approve Steve. C promises ballot two before it votes. D
approved Shirley. Can D still vote for Steve? Lose all the votes and
recover the name without B. See Lamport, *Byzantizing Paxos by
Refinement*, §5, BP3c.
-/

namespace HistoryTests.Saves

open QuorumKit.BPCon QuorumKit.BPCon.Native

private def key (n : UInt8) : ByteArray := ⟨Array.replicate 32 n⟩
private def moon : Drawing := ⟨"moon".toUTF8, 7, key 1 ++ key 2 ++ key 3 ++ key 4, 3⟩
private def steve := "Steve".toUTF8 ++ ⟨#[0]⟩
private def shirley := "Shirley".toUTF8
private def voter (p : UInt8) : Image := ⟨moon, p, {}⟩

-- Reopen from the bytes after each save. The last byte of the text
-- to sign is the sender. The host verifies each signature separately.
private def reopen (save : Save) : Option Image := do
  let p := save.image.peer
  let disk ← Image.read moon p save.image.bytes
  return ⟨moon, p, disk⟩

private def body (save : Save) := save.text.extract 0 (save.text.size - 1)

private def page (save : Save) : Page := ⟨save.image.peer, body save⟩

private def recover : Option ByteArray := do
  let a ← (voter 0).prepare 1
  let c ← (voter 2).prepare 1
  let d ← (voter 3).prepare 1
  let blank := [page a, page c, page d]
  let yes ← (← reopen a).approve 1 steve 0 blank
  let also ← (← reopen c).approve 1 steve 0 blank
  let other ← (← reopen d).approve 1 shirley 0 blank
  guard (body yes = body also)
  guard ((← reopen yes).approve 1 shirley 0 blank).isNone
  guard ((← reopen other).approve 1 steve 0 blank).isNone

  -- B can sign either name. A and C signed Steve.
  let abc : ByteArray := ⟨#[0, 1, 2]⟩
  let first ← (← reopen yes).cast 1 steve (body yes) abc
  let last ← (← reopen other).cast 1 steve (body yes) abc
  guard (body first = body last)
  guard ((← reopen first).cast 1 steve (body yes) abc).isNone
  guard ((← reopen also).cast 1 steve (body first) abc).isNone
  guard ((← reopen also).cast 1 steve (body yes) ⟨#[0, 1, 1]⟩).isNone

  let secondC ← (← reopen also).prepare 2
  guard ((← reopen secondC).cast 1 steve (body yes) abc).isNone
  let secondA ← (← reopen first).prepare 2
  let secondD ← (← reopen last).prepare 2
  let pages := [page secondA, page secondC, page secondD]
  let returning ← reopen secondD
  guard (returning.approve 2 steve 1 blank).isNone
  guard (returning.approve 2 shirley 1 pages).isNone
  guard (returning.approve 2 steve 0 pages).isNone

  let approvalA ← (← reopen secondA).approve 2 steve 1 pages
  let approvalC ← (← reopen secondC).approve 2 steve 1 pages
  let approvalD ← returning.approve 2 steve 1 pages
  guard (body approvalA = body approvalC ∧ body approvalC = body approvalD)

  let acd : ByteArray := ⟨#[0, 2, 3]⟩
  let voteA ← (← reopen approvalA).cast 2 steve (body approvalA) acd
  let voteC ← (← reopen approvalC).cast 2 steve (body approvalA) acd
  let voteD ← (← reopen approvalD).cast 2 steve (body approvalA) acd
  guard (body voteA = body voteC ∧ body voteC = body voteD)
  guard (decision moon.group moon.configuration moon.keys moon.slot 2 steve (body voteD) acd)
  return voteD.text

#guard recover = some ⟨((Subject.mk moon .vote 2 steve).body ++ [3]).toArray⟩

end HistoryTests.Saves
