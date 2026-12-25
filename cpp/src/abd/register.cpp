#include "quorumkit/abd/register.hpp"

#include <bit>
#include <stdexcept>
#include <utility>

#include "quorumkit/abd/register.h"

namespace quorumkit::abd {
namespace {

// Can Bo send a reply while his store is saving? The Lean peer stages
// the image and the reply together. Keep the handle busy until the store
// confirms the save. A failed save leaves the handle stopped.
static_assert(kMaxValue == QUORUMKIT_ABD_MAX_VALUE);
static_assert(static_cast<int>(Phase::kIdle) == QUORUMKIT_ABD_IDLE &&
              static_cast<int>(Phase::kQuery) == QUORUMKIT_ABD_QUERY &&
              static_cast<int>(Phase::kCopy) == QUORUMKIT_ABD_COPY);

quorumkit_abd_bytes Borrow(std::string_view bytes) {
  return {reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size()};
}

std::string Copy(quorumkit_abd_bytes bytes) { return {reinterpret_cast<const char*>(bytes.data), bytes.size}; }

std::optional<Request> Number(Peer peer, uint64_t sequence) {
  if (!sequence) {
    return std::nullopt;
  }

  return Request{peer, sequence};
}

Step Effects(Peer peer, const quorumkit_abd_step& result) {
  Step step;
  step.started = Number(peer, result.started);

  const Request request{peer, result.completed};
  const Tag tag{result.tag.counter, result.tag.writer};
  if (result.result == QUORUMKIT_ABD_READ) {
    step.completed = ReadResult{request, tag, Copy(result.value)};
  } else if (result.result == QUORUMKIT_ABD_WRITTEN) {
    step.completed = WriteReceipt{request, tag};
  }

  step.outgoing.reserve(std::popcount(result.destinations));
  for (auto remaining = result.destinations; remaining; remaining &= remaining - 1) {
    const auto to = static_cast<Peer>(std::countr_zero(remaining));
    step.outgoing.push_back({to, Copy(result.packet)});
  }

  return step;
}

}  // namespace

class Register::State {
 public:
  enum class Open { kCreate, kReopen };

  State(const Options& options, Store& store, Open mode) : peer_(options.peer), lease_(store) {
    if (options.writer == QUORUMKIT_ABD_ALL_WRITERS) {
      throw std::invalid_argument("Invalid register writer");
    }

    const quorumkit_abd_options group{Borrow(options.group),
                                      peer_,
                                      options.size,
                                      options.writer.value_or(QUORUMKIT_ABD_ALL_WRITERS),
                                      Borrow(options.initial),
                                      Borrow(options.encoding)};
    const auto image = store.Load();
    quorumkit_abd_register* handle = nullptr;
    quorumkit_abd_image save{};
    quorumkit_abd_status result;
    if (mode == Open::kCreate) {
      if (image) {
        throw std::logic_error("Register store already exists");
      }

      result = quorumkit_abd_create(&group, &handle, &save);
    } else {
      if (!image) {
        throw std::runtime_error("Missing register store");
      }

      const quorumkit_abd_image saved{image->generation, Borrow(image->bytes)};
      result = quorumkit_abd_reopen(&group, &saved, &handle, &save);
    }

    handle_.reset(handle);
    Publish(result, save);
  }

  Step Read() {
    CheckRunning();
    quorumkit_abd_image save{};
    const auto result = quorumkit_abd_begin_read(handle_.get(), &save);
    return Publish(result, save);
  }

  Step Write(std::string_view value) {
    CheckRunning();
    if (value.size() > kMaxValue) {
      throw std::length_error("Register value too large");
    }

    quorumkit_abd_image save{};
    const auto result = quorumkit_abd_begin_write(handle_.get(), Borrow(value), &save);
    return Publish(result, save);
  }

  Step Receive(Peer sender, std::string_view bytes) {
    CheckRunning();
    if (bytes.size() > QUORUMKIT_ABD_MAX_RECORD) {
      return {};
    }

    quorumkit_abd_image save{};
    const auto result = quorumkit_abd_receive(handle_.get(), sender, Borrow(bytes), &save);
    return Publish(result, save);
  }

  Step Retry() {
    CheckRunning();
    quorumkit_abd_image save{};
    const auto result = quorumkit_abd_retry(handle_.get(), &save);
    return Publish(result, save);
  }

  Status GetStatus() const {
    CheckRunning();
    return status_;
  }

 private:
  struct Lease {
    explicit Lease(Store& store) : store(store) {
      if (store.open_.test_and_set()) {
        throw std::logic_error("Register store already open");
      }
    }

    ~Lease() { store.open_.clear(); }

    Store& store;
  };

  void CheckRunning() const {
    if (!running_) {
      throw std::logic_error("Register is saving or stopped");
    }
  }

  Step Publish(quorumkit_abd_status result, const quorumkit_abd_image& save) {
    if (result == QUORUMKIT_ABD_BUSY) {
      throw std::logic_error("A register call is already pending");
    }
    if (result == QUORUMKIT_ABD_NOT_WRITER) {
      throw std::logic_error("Only the designated writer can change this sign");
    }
    if (result == QUORUMKIT_ABD_INVALID) {
      throw std::invalid_argument("Invalid register group, peer or initial value");
    }

    running_ = false;
    switch (result) {
      case QUORUMKIT_ABD_OK:
        break;
      case QUORUMKIT_ABD_EXHAUSTED:
        throw std::overflow_error("Register counter exhausted");
      case QUORUMKIT_ABD_CONFLICT:
        throw std::runtime_error("Conflicting register values");
      case QUORUMKIT_ABD_LOST_RESERVATION:
        throw std::runtime_error("Register writer lost a reservation");
      case QUORUMKIT_ABD_BAD_IMAGE:
        throw std::runtime_error("Invalid register image");
      default:
        throw std::runtime_error("Register unavailable");
    }

    if (save.generation) {
      lease_.store.Save({save.generation, Copy(save.bytes)});
    }

    quorumkit_abd_step reply;
    if (quorumkit_abd_release(handle_.get(), &reply) != QUORUMKIT_ABD_OK) {
      throw std::logic_error("Missing register step");
    }

    status_ = {
        {reply.local.counter, reply.local.writer}, static_cast<Phase>(reply.phase), Number(peer_, reply.pending)};
    auto step = Effects(peer_, reply);
    running_ = true;
    return step;
  }

  const Peer peer_;
  Lease lease_;
  std::unique_ptr<quorumkit_abd_register, decltype(&quorumkit_abd_close)> handle_{nullptr, quorumkit_abd_close};
  Status status_{};
  bool running_ = false;
};

Register::Register(std::unique_ptr<State> state) : state_(std::move(state)) {}
Register::~Register() = default;
Register::Register(Register&&) noexcept = default;

Register Register::Create(Options options, Store& store) {
  return Register(std::make_unique<State>(options, store, State::Open::kCreate));
}

Register Register::Reopen(Options options, Store& store) {
  return Register(std::make_unique<State>(options, store, State::Open::kReopen));
}

Step Register::BeginRead() { return state_->Read(); }
Step Register::BeginWrite(std::string value) { return state_->Write(value); }
Step Register::Receive(Peer sender, std::string_view bytes) { return state_->Receive(sender, bytes); }
Step Register::Retry() { return state_->Retry(); }
Status Register::GetStatus() const { return state_->GetStatus(); }

}  // namespace quorumkit::abd
