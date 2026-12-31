// A seed uses the same private import as the C voter. Return each book
// to the Java owner before it can authorize the next disk operation.
#include "seed.hpp"

#include <cstring>

#include "handle.hpp"

namespace quorumkit::raft::java {
namespace {

namespace recovery = backup::recovery;

class Import final : public quorumkit::java::Handle {
 public:
  const std::string& Call(int operation, uint64_t argument, std::string_view request) override {
    peer::Writer out;
    if (operation == 0 && !job_) {
      Open(request);
      out.Bytes(job_->Source().state);
    } else if (operation == 1 && request.empty() && job_ && (argument == 1 || argument == 2)) {
      using Mode = recovery::Seed::Mode;
      job_->Begin(argument == 1 ? Mode::kCreate : Mode::kResume);
      job_->Build();
      out.Bytes(job_->Reopen());
    } else if (operation == 2 && request.empty() && job_) {
      const auto result = job_->Publish();
      out.Bytes(result.source_group);
      out.Position(result.source);
      out.Bytes(result.target_group);
      out.Position(result.target);
    } else {
      throw std::logic_error("Invalid seed event");
    }

    reply_ = std::move(out.data);
    return reply_;
  }

 private:
  void Open(std::string_view request) {
    peer::Reader input{request};
    const auto path = input.Bytes(4096);
    if (path.empty() || path.find('\0') != std::string::npos) throw peer::InvalidPacket();
    recovery::Ticket ticket{input.Name(), input.Number(), {}};
    const auto decision = input.Bytes(ticket.decision.size());
    if (decision.size() != ticket.decision.size()) throw peer::InvalidPacket();
    std::memcpy(ticket.decision.data(), decision.data(), decision.size());

    recovery::SeedRequest target{input.Name(), input.Name(), input.Name(), {input.Number(), input.Number()}};
    input.End();
    job_ = std::make_unique<recovery::Seed>(recovery::Claim::Resume(path, ticket), std::move(target));
  }

  std::unique_ptr<recovery::Seed> job_;
  std::string reply_;
};

}  // namespace
}  // namespace quorumkit::raft::java

extern "C" [[gnu::visibility("default")]] quorumkit::java::Handle* qk_java_raft_seed() noexcept {
  try {
    return new quorumkit::raft::java::Import();
  } catch (...) {
    return nullptr;
  }
}
