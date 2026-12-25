#include <optional>
#include <utility>

#include "../staging.hpp"
#include "handle.hpp"
#include "quorumkit/paxos/ring/unicast.hpp"
#include "record_io.hpp"

namespace quorumkit::paxos::ring::java {
namespace {

// Can B send a vote before Java saves Steve? Return the image first.
// The Java peer has to publish it before decoding the decision or
// releasing any of the outgoing packets.
void WritePath(bytes::Writer& out, const Path& path) {
  out.Count(path.size());
  for (auto peer : path) {
    out.Byte(peer);
  }
}

void WriteRoute(bytes::Writer& out, const Route& route) {
  out.Long(route.ballot);
  WritePath(out, route.path);
}

class Bridge final : public quorumkit::java::Handle {
 public:
  const std::string& Call(int op, uint64_t sender, std::string_view request) override {
    store_.image.reset();
    output_ = {};
    Step step;
    try {
      step = Run(static_cast<Op>(op), sender, request);
    } catch (const BallotsExhausted&) {
      output_.Byte(1);
      return output_.data;
    }

    output_.Byte(0);
    output_.Bytes(store_.image ? std::string_view(*store_.image) : std::string_view{});
    const auto status = peer_->GetStatus();
    WriteRoute(output_, status.pinned);
    output_.Long(status.accepted);
    output_.Count(status.promises);
    output_.Byte(status.delivered);

    WriteRoute(output_, step.route);
    WritePath(output_, step.passed);
    output_.Count(step.ready.size());
    for (const auto& decision : step.ready) {
      output_.Long(decision.slot);
      output_.Bytes(decision.command.value());
    }

    output_.Count(step.outgoing.size());
    for (const auto& packet : step.outgoing) {
      output_.Byte(packet.to);
      output_.Bytes(packet.bytes);
    }
    return output_.data;
  }

 private:
  // Operation numbers in org.quorumkit.paxos.ring.Replica.
  enum class Op : int { kCreate, kReopen, kPropose, kReceive, kRetry };

  Step Run(Op op, Peer sender, std::string_view request) {
    bytes::Reader in{request};
    if (!peer_ && (op == Op::kCreate || op == Op::kReopen)) {
      Group group{in.Bytes(kMaxGroupBytes), sender, in.Byte()};
      if (in.Byte()) {
        store_.image.emplace(in.data);
      } else {
        in.End();
      }
      peer_.emplace(op == Op::kCreate ? Unicast::Create(std::move(group), store_)
                                      : Unicast::Reopen(std::move(group), store_));
      return {};
    }
    if (!peer_) {
      throw std::logic_error("Open the ring store first");
    }

    switch (op) {
      case Op::kPropose: {
        Path path(in.Byte());
        for (auto& voter : path) {
          voter = in.Byte();
        }
        return peer_->Propose(std::move(path), in.data);
      }
      case Op::kReceive:
        return peer_->Receive(sender, request);
      case Op::kRetry:
        return peer_->Retry();
      default:
        throw bytes::InvalidPacket();
    }
  }

  paxos::java::Staging store_;
  std::optional<Unicast> peer_;
  bytes::Writer output_;
};

}  // namespace
}  // namespace quorumkit::paxos::ring::java

extern "C" [[gnu::visibility("default")]] quorumkit::java::Handle* qk_java_ring_create() noexcept {
  try {
    return new quorumkit::paxos::ring::java::Bridge();
  } catch (...) {
    return nullptr;
  }
}
