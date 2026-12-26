import QuorumKit.Paxos.Native
import QuorumKit.Paxos.Native.Fast

/-!
# Can A reuse ballot 4 after a crash?

A, B and C run a till. A saves its promise for 4, sends one request
and crashes. B has promised 5. Which number should A try next?
-/

namespace BallotTests

open QuorumKit.Paxos

example : Native.nextBallot 3 0 4 = 7 := by decide
example : Native.nextBallot 3 0 5 = 7 := by decide
example : Native.ballotOwner 3 7 = 0 := by decide
example : Native.nextBallot 3 1 4 = 5 := by decide
example : Native.nextBallot 3 3 4 = 0 := by decide

-- A owns both 1 and 2 in Fast Paxos. Its next pair is 7 and 8.
example : Native.Fast.nextRound 3 0 1 false = 2 := by decide
example : Native.Fast.nextRound 3 0 3 true = 7 := by decide
example : Native.Fast.nextRound 3 0 3 false = 8 := by decide

-- C owns the last direct ballot. Only the fast half of the last pair fits.
private def last : Ballot := 18446744073709551615

example : Native.nextBallot 3 1 (last - 1) = 0 := by decide
example : Native.nextBallot 3 2 (last - 1) = last := by decide
example : Native.nextBallot 3 2 last = 0 := by decide
example : Native.Fast.nextRound 64 63 (last - 1) true = last := by decide
example : Native.Fast.nextRound 64 63 (last - 1) false = 0 := by decide

end BallotTests
