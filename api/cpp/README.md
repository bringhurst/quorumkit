# QuorumKit for C++

Drive Raft and Paxos replicas or an ABD register from your event loop.
Connect your own storage, transport and application code.

Alice changes the name in file 1042 from Dave to Steve. Why does the
[first program](examples/raft/correction.cpp) put that change at index 2?

[Get started with C++: run one voter and then three](https://quorumkit.org/docs/tutorials/first-replica)

To cut power after the correction, link `QuorumKit::RaftSimulation`
and include `<quorumkit/raft/simulation.hpp>`. Follow the [change of leader](../../tests/cpp/raft/simulation.cpp)
through `Handoff`. `Submit` returns the previous name and a log position.
Use `ReadAtLeast` to wait for the front desk to replay that position.
