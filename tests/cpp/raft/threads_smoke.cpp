#include <array>
#include <barrier>
#include <cassert>
#include <thread>

#include "quorumkit/raft/replica.hpp"

int main() {
  constexpr int workers = 6;
  for (unsigned wave = 0; wave < 3; ++wave) {
    std::barrier start(workers);
    std::array<std::thread, workers> threads;
    for (unsigned peer = 0; peer < workers; ++peer) {
      threads[peer] = std::thread([&, peer] {
        start.arrive_and_wait();
        auto replica = quorumkit::raft::Replica::Create({.term = 1, .voted_for = 0, .has_vote = false}, {});
        assert(replica);

        const std::array<uint64_t, 1> voters{peer};
        auto status = replica->BeginCampaign({.voters = voters}, peer, 100);
        assert(status && status->role == QUORUMKIT_RAFT_LEADER);
        assert(status->hard_state.term == 2 && status->hard_state.voted_for == peer);

        for (uint64_t index = 1; index <= 64; ++index) {
          auto position = replica->AppendLocal(64);
          assert(position && position->index == index && position->term == 2);
        }
      });
    }

    for (auto& thread : threads) {
      thread.join();
    }
  }
}
