---
sidebar_label: Papers worth arguing with
---

# Change one rule

Print Figure 2 of the [Raft paper][raft]. Find a rule that looks
expensive. Cross it out. Now read the paper about what just broke.

## Can we change who votes?

- Start with §6, then [Ongaro's correction][erratum] on single-server
  changes. A difference of one voter feels so harmless. Compare with the
  two-step protocol in [the thesis][thesis], §4.3.
- Move configuration out of the log: [MongoRaftReconfig][mongo-design]
  and [its TLA+ proof][mongo-proof]. Which history now tells you who votes?
- Keep a lightweight voter: [Pirogue][pirogue]. QuorumKit uses full log
  replicas. A learner stores entries and has no vote yet.
- Change which quorums need to intersect: [Flexible Paxos][flexible].
  Before trying that in Raft, find every use of a shared voter.

## Can we do less waiting?

- [Raft Refloated][refloated] experiments with election timing and backoff.
- [PolarFS][polarfs] and [out-of-order Raft][out-of-order] let work pass
  other work. What happens to the hole when the leader dies?
- [CURP][curp] exploits commands that commute. QuorumKit sees opaque bytes.
- [LeaseGuard][leaseguard] and [reconfigurable reads][read-reconfig] ask
  how a fast read survives an election or a change of voters.
- [Follower repair][repair] changes the search for a shared prefix.
  [LSM-Raft][lsm-raft] changes what a compacted entry can stand for.

## How much of that can we prove?

Read [Verdi][verdi] and [Planning for Change][planning] for the trip from
network events to linearizability in Coq. Watch for the boundaries around
membership and compaction. [Adore][adore] compares reconfiguration schemes
using histories of elections and commits.

Finally, let a replica lie. [ENGRAFT][engraft] changes the fault model
with trusted execution. A signature on a lie still verifies. QuorumKit
assumes crash faults.

These are alternative designs and proofs. For what runs here, see the
[QuorumKit proof map](./raft-proof-guide.md).

[raft]: https://raft.github.io/raft.pdf
[erratum]: https://groups.google.com/g/raft-dev/c/t4xj6dJTP6E/m/d2D9LrWRza8J
[thesis]: https://web.stanford.edu/~ouster/cgi-bin/papers/OngaroPhD.pdf
[mongo-design]: https://doi.org/10.4230/LIPIcs.OPODIS.2021.26
[mongo-proof]: https://arxiv.org/abs/2109.11987
[pirogue]: https://escholarship.org/uc/item/6r48947x
[flexible]: https://doi.org/10.4230/LIPIcs.OPODIS.2016.25
[refloated]: https://doi.org/10.1145/2723872.2723876
[polarfs]: https://www.vldb.org/pvldb/vol11/p1849-cao.pdf
[out-of-order]: https://doi.org/10.21655/ijsi.1673-7288.00257
[curp]: https://www.usenix.org/conference/nsdi19/presentation/park
[leaseguard]: https://arxiv.org/abs/2512.15659
[read-reconfig]: https://arxiv.org/abs/2404.05470
[repair]: https://doi.org/10.1007/s11704-019-8349-0
[lsm-raft]: https://doi.org/10.1145/3769805
[verdi]: https://homes.cs.washington.edu/~mernst/pubs/verify-distsystem-pldi2015.pdf
[planning]: https://homes.cs.washington.edu/~mernst/pubs/raft-proof-cpp2016.pdf
[adore]: https://www.cs.yale.edu/flint/publications/adore.pdf
[engraft]: https://doi.org/10.1145/3548606.3560639
