#pragma once

#include "handle.hpp"
#include "queue.hpp"

namespace quorumkit::raft::java {

// The Java worker owns this handle. Only Pin runs on the voter thread.
// The caller holds the job lock until the borrow of the voter ends.
class Export final : public quorumkit::java::Handle {
 public:
  const std::string& Call(int operation, uint64_t, std::string_view request) override {
    if (operation == 0 && !job_) {
      peer::Reader input{request};
      const auto spool = input.Bytes(4096);
      if (spool.empty() || spool.find('\0') != std::string::npos) throw peer::InvalidPacket();
      backup::Source source{input.Name(), input.Name(), input.Name(), input.Name(), input.Number()};
      backup::Budget budget{input.Number(), input.Number()};
      input.End();
      job_ = std::make_unique<backup::Copy>(spool, std::move(source), budget);
    } else if (operation == 1 && request.empty() && job_ && job_->Next() == backup::Copy::Phase::kPinned) {
      job_->Step();
      job_->Step();
    } else {
      throw std::logic_error("Invalid backup event");
    }
    return ok_;
  }

  int32_t Pin(peer::Endpoint& voter, uint64_t* cut) {
    if (!job_ || job_->Next() != backup::Copy::Phase::kReserved) return 2;
    if (!job_->Pin(voter)) return 1;
    const auto position = job_->Position();
    cut[0] = position.term;
    cut[1] = position.index;
    return 0;
  }

 private:
  std::unique_ptr<backup::Copy> job_;
  const std::string ok_{"1"};
};

}  // namespace quorumkit::raft::java
