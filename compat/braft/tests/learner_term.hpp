#pragma once

#include <braft/storage.h>

#include <cerrno>
#include <filesystem>
#include <future>
#include <memory>
#include <vector>

#include "node_case.hpp"

namespace quorumkit::braft::test {

// A learner remembers a higher term from an earlier election. Its first
// reply makes the leader step down during add_peer, before any new voter
// list can commit. Use real disks and RPCs on both Node implementations.
class LearnerTerm final : public NodeCase {
 public:
  void on_leader_start(int64_t term) override {
    if (elections_++ == 0) {
      first_.set_value(term);
    } else {
      again_.set_value(term);
    }
  }

  void on_configuration_committed(const ::braft::Configuration& voters, int64_t) override {
    applied_.push_back(voters);
  }

  void on_apply(::braft::Iterator& records) override {
    for (; records.valid(); records.next()) {
      if (auto* done = records.done()) {
        done->Run();
      }
    }
  }

  int Run(const std::filesystem::path& root, const ::braft::PeerId& north, const ::braft::PeerId& south) {
    LearnerTerm learner;
    Completion add, write;
    ::braft::Node leader("registry", north);
    ::braft::Node joining("registry", south);

    auto original = Options(root / "north");
    original.initial_conf.add_peer(north);
    Check(leader.init(original) == 0, "open north office");
    const auto term = Wait(first_, "elect north office");

    // Give the south office a term and no voter list. It cannot start
    // an election of its own before the membership change.
    auto options = learner.Options(root / "south");
    const auto higher = term + 7;
    {
      std::unique_ptr<::braft::RaftMetaStorage> disk(::braft::RaftMetaStorage::create(options.raft_meta_uri));
      Check(disk && disk->init().ok(), "open learner term store");
      Check(disk->set_term_and_votedfor(higher, {}, "registry_7").ok(), "save learner term");
    }
    Check(joining.init(options) == 0, "open south office");

    leader.add_peer(south, &add);
    const int result = Wait(add.code, "finish learner change");
    Check(result != 0, "learner joined after a higher term reply");

    const auto next = Wait(again_, "reelect north office");
    Check(next > higher, "new election ignored learner term");

    std::vector<::braft::PeerId> peers;
    Check(leader.list_peers(&peers).ok() && original.initial_conf.equals(peers), "learner became a voter");
    Submit(leader, next, "Steve", write);
    Check(Wait(write.code, "apply correction") == 0, "cannot commit under original voters");

    leader.shutdown(nullptr);
    joining.shutdown(nullptr);
    leader.join();
    joining.join();

    // Inspect callbacks after join. The public view alone could hide a
    // change that briefly made it through the application.
    Check(!applied_.empty(), "missing initial configuration");
    for (const auto& voters : applied_) {
      Check(voters.equals(peers), "application saw the failed change");
    }

    return result;
  }

 private:
  unsigned elections_ = 0;
  std::promise<int64_t> first_, again_;
  std::vector<::braft::Configuration> applied_;
};

}  // namespace quorumkit::braft::test
