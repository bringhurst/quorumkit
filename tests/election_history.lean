import QuorumKit.ElectionHistory

namespace QuorumKit.ElectionHistory

private def voters : List Peer := [1, 2, 3]

private def run (actions : List Action) : Option Cluster :=
  actions.foldlM (step voters) {}

private def winners (cluster : Cluster) : List (Peer × UInt64) :=
  cluster.winners.map fun c => (c.candidate, c.term)

/-- Both candidates start in term one. Deliver candidate one's request to
voter two ahead of the requests from candidate three. Voter two crashes
after sending its grant. The unseen request from candidate three reaches
it after restart. Replay the delayed grant and drop the conflicting request. -/
private def competing : List Action :=
  [.timeout 1, .timeout 3, .request 2, .crash 2, .restart 2, .request 2, .reply 0, .reply 0, .drop 2]

example : (run competing).map winners = some [(1, 1)] := by decide

example : (run competing).map (fun c => (c.nodes 2).hard.votedFor) = some (some 1) := by decide

/-- A leader can crash, start a new campaign, and receive a grant from its
first term. That grant cannot finish the new campaign. A fresh grant can. -/
private def staleReply : List Action :=
  competing ++ [.crash 1, .restart 1, .timeout 1, .reply 2]

example : (run staleReply).map winners = some [(1, 1)] := by decide

example : (run (staleReply ++ [.request 1, .reply 0])).map winners = some [(1, 2), (1, 1)] := by decide

end QuorumKit.ElectionHistory
