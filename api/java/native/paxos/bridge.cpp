#include <optional>
#include <system_error>
#include <utility>
#include <vector>

#include "handle.hpp"
#include "journal.hpp"
#include "quorumkit/paxos/driver.hpp"
#include "record_io.hpp"

namespace quorumkit::paxos::java {
namespace {

// Each mask names the voters in one minimal set. C++ checks the policy
// against the saved disk before the first packet leaves the replica.
std::vector<uint64_t> Masks(bytes::Reader& in) {
  const auto count = in.Number(4);
  if (count == 0 || count > 64) {
    throw bytes::InvalidPacket();
  }

  std::vector<uint64_t> masks(count);
  for (auto& mask : masks) {
    mask = in.Number();
  }
  return masks;
}

class Bridge final : public quorumkit::java::Handle {
 public:
  const std::string& Call(int op, uint64_t peer, std::string_view request) override {
    output_ = {};

    // A limit rejects the call before a save. Keep the voter available
    // for new packets. Other failures close the handle in Java.
    Step step;
    try {
      step = Run(static_cast<Op>(op), peer, request);
    } catch (const BallotsExhausted&) {
      output_.Byte(1);
      return output_.data;
    } catch (const LogFull&) {
      output_.Byte(2);
      return output_.data;
    } catch (const std::system_error& failure) {
      output_.Byte(3);
      output_.Bytes(failure.what());
      return output_.data;
    }

    const auto status = driver_->GetStatus();
    output_.Byte(0);
    store_.Write(output_);

    output_.Byte(static_cast<uint8_t>(status.phase));
    output_.Long(status.ballot);
    output_.Long(status.promised);
    output_.Long(status.delivered);
    output_.Long(status.last_open);
    output_.Long(status.issued.value_or(0));  // The phase distinguishes a new leader from a follower.
    output_.Count(status.checkpoint_bytes);
    if (checkpoints_) {
      output_.Long(status.cut);
      output_.Byte(step.restored.has_value());
      if (step.restored) {
        output_.Bytes(step.restored->state);
      }
    }

    output_.Long(step.submitted);
    output_.Byte(step.more);
    output_.Long(step.started_read ? step.started_read->slot : 0);
    if (step.started_read) {
      output_.Long(step.started_read->ballot);
    }

    output_.Count(step.ready.size());
    for (const auto& decision : step.ready) {
      output_.Long(decision.slot);
      if (decision.command) {
        output_.Byte(1);
        output_.Bytes(*decision.command);
      } else if (decision.barrier) {
        output_.Byte(2);
        output_.Long(decision.barrier->ballot);
      } else {
        output_.Byte(0);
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
  enum class Op : int {
    kCreate,
    kPrepare,
    kSubmit,
    kReceive,
    kRetry,
    kReopen,
    kRead,
    kSaveCheckpoint,
    kCatchUp,
    kCreateSets,
    kReopenSets
  };

  template <class Group>
  Step Open(Group options, bytes::Reader& in, bool create) {
    auto format = in.Bytes(kMaxFormatBytes);
    if (!format.empty()) {
      options.checkpoint_format = std::move(format);
      checkpoints_ = true;
    }

    auto& journal = store_.Open(in);
    driver_.emplace(create ? Driver::Create(std::move(options), journal) : Driver::Reopen(std::move(options), journal));

    Step step;
    step.restored = driver_->GetCheckpoint();
    return step;
  }

  Step Run(Op op, Peer peer, std::string_view request) {
    if ((op == Op::kCreateSets || op == Op::kReopenSets) && !driver_) {
      bytes::Reader in{request};
      FamilyOptions group{in.Bytes(kMaxGroupBytes), peer, in.Number(), Masks(in), Masks(in)};
      return Open(std::move(group), in, op == Op::kCreateSets);
    }

    if ((op == Op::kCreate || op == Op::kReopen) && !driver_) {
      bytes::Reader in{request};
      Options options{in.Bytes(kMaxGroupBytes), peer, {in.Number(), in.Number(), in.Number()}};
      return Open(std::move(options), in, op == Op::kCreate);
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
      case Op::kRead:
        return driver_->BeginReadBarrier();
      case Op::kRetry:
        return driver_->Retry();
      case Op::kCatchUp:
        return driver_->CatchUp(peer);
      case Op::kSaveCheckpoint:
        driver_->SaveCheckpoint({driver_->GetStatus().delivered, std::string(request)});
        return {};
      default:
        throw bytes::InvalidPacket();
    }
  }

  bool checkpoints_ = false;
  StagedJournal store_;
  std::optional<Driver> driver_;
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
