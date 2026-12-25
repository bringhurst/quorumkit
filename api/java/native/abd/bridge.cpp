#include <optional>
#include <utility>

#include "handle.hpp"
#include "quorumkit/abd/register.hpp"
#include "record_io.hpp"

namespace quorumkit::abd::java {
namespace {

// May a packet leave the register before Java has saved the new tag?
// Keep each event inside a staging store. Java publishes its final image
// before releasing the packets and closes this handle if the save fails.
class Staging final : public Store {
 public:
  std::optional<Image> Load() override { return std::exchange(image, std::nullopt); }
  void Save(Image next) override { image = std::move(next); }

  std::optional<Image> image;
};

class Bridge final : public quorumkit::java::Handle {
 public:
  const std::string& Call(int op, uint64_t peer, std::string_view request) override {
    store_.image.reset();
    const auto step = Run(static_cast<Op>(op), peer, request);
    const auto status = register_->GetStatus();

    output_ = {};
    output_.Long(store_.image ? store_.image->generation : 0);
    if (store_.image) {
      output_.Bytes(store_.image->bytes);
    }

    Write(status.local);
    output_.Byte(static_cast<uint8_t>(status.phase));
    output_.Long(status.pending ? status.pending->sequence : 0);
    output_.Long(step.started ? step.started->sequence : 0);
    if (!step.completed) {
      output_.Byte(0);
    } else if (const auto* answer = std::get_if<ReadResult>(&*step.completed)) {
      output_.Byte(1);
      output_.Long(answer->request.sequence);
      Write(answer->tag);
      output_.Bytes(answer->value);
    } else {
      const auto& receipt = std::get<WriteReceipt>(*step.completed);
      output_.Byte(2);
      output_.Long(receipt.request.sequence);
      Write(receipt.tag);
    }

    output_.Count(step.outgoing.size());
    for (const auto& packet : step.outgoing) {
      output_.Long(packet.to);
      output_.Bytes(packet.bytes);
    }
    return output_.data;
  }

 private:
  // Operation numbers in org.quorumkit.abd.Register.
  enum class Op : int { kCreate, kReopen, kRead, kWrite, kReceive, kRetry };

  void Write(Tag tag) {
    output_.Long(tag.counter);
    output_.Long(tag.writer);
  }

  Step Run(Op op, Peer peer, std::string_view request) {
    if (!register_) {
      if (op != Op::kCreate && op != Op::kReopen) {
        throw std::logic_error("Open the register first");
      }

      bytes::Reader in{request};
      Options options{in.Bytes(), peer, in.Number(), in.Number(), in.Bytes(), in.Bytes()};
      if (options.writer == UINT64_MAX) {
        options.writer.reset();
      }

      if (!in.data.empty()) {
        store_.image = Image{in.Number(), in.Bytes()};
      }
      in.End();
      register_.emplace(op == Op::kCreate ? Register::Create(std::move(options), store_)
                                          : Register::Reopen(std::move(options), store_));
      return {};
    }

    switch (op) {
      case Op::kRead:
        return register_->BeginRead();
      case Op::kWrite:
        return register_->BeginWrite(std::string(request));
      case Op::kReceive:
        return register_->Receive(peer, request);
      case Op::kRetry:
        return register_->Retry();
      default:
        throw bytes::InvalidPacket();
    }
  }

  Staging store_;
  std::optional<Register> register_;
  bytes::Writer output_;
};

}  // namespace
}  // namespace quorumkit::abd::java

extern "C" [[gnu::visibility("default")]] quorumkit::java::Handle* qk_java_abd_create() noexcept {
  try {
    return new quorumkit::abd::java::Bridge();
  } catch (...) {
    return nullptr;
  }
}
