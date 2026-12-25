import QuorumKit.Paxos.History.Journal
import QuorumKit.Paxos.Native

/-!
# What did B save twice?

B gets the same request twice in ballot four. Check that one record
covers both replies. Now raise the promise and try that request again.
An empty order, a hole and a read marker must survive as three different
entries. See Lamport, *Paxos Made Simple*, §§2.5 and 3.
-/

namespace HistoryTests.Journal
open QuorumKit.Paxos QuorumKit.Paxos.Journal

private abbrev Disk := Compact (Entry String) String
private def empty : Disk := start "Moon"
private def order : Vote (Entry String) := ⟨4, .command ""⟩
private def marker : Vote (Entry String) := ⟨4, .barrier 1⟩
private def batch : List (Change (Entry String) String) :=
  [.promise 4, .vote 8 ⟨4, .hole⟩, .vote 9 order, .vote 10 marker]

private def saved := (replay empty batch).getD empty

example : replay empty batch = some saved := rfl
example : saved.suffix.accepted 8 = some ⟨4, .hole⟩ := rfl
example : saved.suffix.accepted 9 = some order := rfl
example : saved.suffix.accepted 10 = some marker := rfl
example : vote saved 9 order = [] := rfl
example : replay saved [.vote 9 ⟨4, .hole⟩] = none := rfl
example : replay saved [.vote 9 marker] = none := rfl
example : replay saved [.promise 5, .vote 9 order] = none := rfl
example : recover empty [batch, [.promise 5, .vote 9 order]] = none := rfl

-- The host compares the full entry. A hole and the empty command
-- both carry zero command bytes. The tags still differ.
example : checkVote 0 9 4 4 4 true = .reply := rfl
example : checkVote 0 9 4 4 4 false = .refuse := rfl
example : checkVote 0 9 5 4 4 true = .refuse := rfl
example : checkVote 0 9 5 4 5 true = .save := rfl
example : checkVote 0 9 5 6 7 true = .refuse := rfl
example : checkVote 9 9 5 0 7 false = .refuse := rfl
example : checkVote 9 (9 + 65536) 5 0 7 false = .save := rfl
example : checkVote 9 (9 + 65537) 5 0 7 false = .refuse := rfl

#guard Native.checkVote (2^63 - 2) (2^63 - 1) 5 0 7 false == 2
#guard Native.checkVote (2^63 - 1) (2^63) 5 0 7 false == 0

-- A late copy through nine must keep the vote B saved during transfer.
private def receipt : Checkpoint String := ⟨9, "paid"⟩
private def installed := (replay saved [.install receipt]).getD empty
example : installed.checkpoint = receipt := rfl
example : installed.suffix.accepted 9 = none := rfl
example : installed.suffix.accepted 10 = some marker := rfl
example : replay installed [.vote 9 ⟨7, .command "Bo"⟩] = none := rfl

-- B missed prepare seven. Saving its first vote in seven raises the
-- promise for every slot, including the ones B has never seen.
private def later := (replay installed [.vote 10 ⟨7, .barrier 1⟩]).getD empty
example : later.suffix.promised = 7 := rfl
example : later.suffix.accepted 10 = some ⟨7, .barrier 1⟩ := rfl
example : replay later [.vote 11 order] = none := rfl
example : replay later [.promise 7] = none := rfl

end HistoryTests.Journal
