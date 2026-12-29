#include <optional>
#include <utility>

#include "../staging.hpp"
#include "handle.hpp"
#include "quorumkit/paxos/fast/drawing.hpp"
#include "record_io.hpp"

namespace quorumkit::paxos::fast::java {
namespace {

// Did E's vote reach disk? Return the new image before the packets
// and the decision. DrawingHost publishes it before applying the decision.
class Bridge final : public quorumkit::java::Handle {
 public:
  const std::string& Call(int op, uint64_t argument, std::string_view request) override {
    store_.image.reset();
    output_ = {};
    Step step;
    try {
      step = Run(static_cast<Op>(op), argument, request);
    } catch (const BallotsExhausted&) {
      output_.Byte(1);
      return output_.data;
    }

    output_.Byte(0);
    output_.Bytes(store_.image ? std::string_view(*store_.image) : std::string_view{});
    const auto status = peer_->GetStatus();
    output_.Long(status.promised);
    output_.Long(status.accepted);
    output_.Long(status.preparing);
    output_.Long(status.open);
    output_.Byte(status.delivered);
    paxos::java::WriteDrawing(output_, step.ready, step.outgoing);
    return output_.data;
  }

 private:
  // Operation numbers in DrawingHost and org.quorumkit.paxos.fast.Replica.
  enum class Op : int { kCreate, kReopen, kOpenFast, kPropose, kRecover, kReceive, kRetry };

  Step Run(Op op, uint64_t argument, std::string_view request) {
    if (!peer_ && (op == Op::kCreate || op == Op::kReopen)) {
      bytes::Reader in{request};
      Group group{in.Bytes(kMaxGroupBytes), argument, {in.Byte(), in.Byte(), in.Byte(), in.Byte()}};
      if (in.Byte()) {
        store_.image.emplace(in.data);
      } else {
        in.End();
      }
      peer_.emplace(op == Op::kCreate ? Drawing::Create(std::move(group), store_)
                                      : Drawing::Reopen(std::move(group), store_));
      return {};
    }
    if (!peer_) {
      throw std::logic_error("Open the Fast Paxos store first");
    }

    switch (op) {
      case Op::kOpenFast:
        return peer_->OpenFast();
      case Op::kPropose:
        return peer_->Propose(argument, request);
      case Op::kRecover:
        return peer_->Recover(request);
      case Op::kReceive:
        return peer_->Receive(argument, request);
      case Op::kRetry:
        return peer_->Retry();
      default:
        throw bytes::InvalidPacket();
    }
  }

  paxos::java::Staging store_;
  std::optional<Drawing> peer_;
  bytes::Writer output_;
};

}  // namespace
}  // namespace quorumkit::paxos::fast::java

extern "C" [[gnu::visibility("default")]] quorumkit::java::Handle* qk_java_fast_create() noexcept {
  try {
    return new quorumkit::paxos::fast::java::Bridge();
  } catch (...) {
    return nullptr;
  }
}
