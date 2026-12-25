#include <optional>
#include <utility>

#include "handle.hpp"
#include "quorumkit/paxos/driver.hpp"
#include "record_io.hpp"

namespace quorumkit::paxos::java {
namespace {

// What if Java cannot save the promise? Stage the final disk image with
// the reply. Java saves it before publishing any decision or packet. A
// failed write closes the handle, so no later call can use that promise.
class Bridge final : public quorumkit::java::Handle {
 public:
  const std::string& Call(int op, uint64_t peer, std::string_view request) override {
    image_.clear();
    const Step step = Run(static_cast<Op>(op), peer, request);
    const auto status = driver_->GetStatus();

    output_ = {};
    output_.Bytes(image_);
    output_.Byte(static_cast<uint8_t>(status.phase));
    output_.Long(status.ballot);
    output_.Long(status.promised);
    output_.Long(status.delivered);
    output_.Long(step.submitted);
    output_.Byte(step.more);

    output_.Count(step.ready.size());
    for (const auto& decision : step.ready) {
      output_.Long(decision.slot);
      output_.Byte(decision.command.has_value());
      if (decision.command) {
        output_.Bytes(*decision.command);
      }
    }

    output_.Count(step.outgoing.size());
    for (const auto& packet : step.outgoing) {
      output_.Long(packet.to);
      output_.Bytes(packet.bytes);
    }
    return output_.data;
  }

 private:
  // Operation numbers in org.quorumkit.paxos.Replica.
  enum class Op : int { kOpen, kPrepare, kSubmit, kReceive, kRetry };

  Step Run(Op op, Peer peer, std::string_view request) {
    if (op == Op::kOpen && !driver_) {
      bytes::Reader in{request};
      Options options{in.Bytes(kMaxGroupBytes), peer, {in.Number(), in.Number(), in.Number()}};
      std::optional<std::string_view> saved;
      if (in.Byte()) {
        saved = in.data;
      } else {
        in.End();
      }

      driver_.emplace(std::move(options), [this](std::string image) { image_ = std::move(image); }, saved);
      return {};
    }

    if (!driver_) {
      throw std::logic_error("Open the Paxos store first");
    }
    switch (op) {
      case Op::kPrepare:
        return driver_->Prepare();
      case Op::kSubmit:
        return driver_->Submit(request);
      case Op::kReceive:
        return driver_->Receive(peer, request);
      case Op::kRetry:
        return driver_->Retry();
      default:
        throw bytes::InvalidPacket();
    }
  }

  std::optional<Driver> driver_;
  std::string image_;
  bytes::Writer output_;
};

}  // namespace
}  // namespace quorumkit::paxos::java

extern "C" [[gnu::visibility("default")]] quorumkit::java::Handle* qk_java_paxos_create() noexcept {
  try {
    return new quorumkit::paxos::java::Bridge();
  } catch (...) {
    return nullptr;
  }
}
