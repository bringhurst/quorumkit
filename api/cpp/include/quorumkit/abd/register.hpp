#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

namespace quorumkit::abd {

// Can Bob read Steve after Alice loses power? Give each door a register
// peer and its own disk. A read asks a majority, then copies the highest
// pair to a majority before returning it. See ABD, section 4.
using Peer = uint64_t;
inline constexpr size_t kMaxValue = 65536;

struct Options {
  std::string group;  // A fresh name for this register, 1 to 255 bytes.
  Peer peer;
  uint64_t size;               // Fixed membership, numbered 0 through size - 1.
  std::optional<Peer> writer;  // Sole writer, or std::nullopt for all members.
  std::string initial;
  std::string encoding = "bytes";  // The agreed value format, 1 to 255 bytes.
};

struct Tag {
  uint64_t counter;
  Peer writer;

  bool operator==(const Tag&) const = default;
};

struct Request {
  Peer owner;
  uint64_t sequence;

  bool operator==(const Request&) const = default;
};

struct Packet {
  Peer to;
  std::string bytes;
};

struct ReadResult {
  Request request;
  Tag tag;
  std::string value;
};

struct WriteReceipt {
  Request request;
  Tag tag;
};

struct Step {
  std::optional<Request> started;  // Also set for a call that finishes immediately.
  std::vector<Packet> outgoing;
  std::optional<std::variant<ReadResult, WriteReceipt>> completed;
};

enum class Phase { kIdle, kQuery, kCopy };

struct Status {
  Tag local;  // The local disk can lag behind another peer.
  Phase phase;
  std::optional<Request> pending;
};

struct Image {
  uint64_t generation;
  std::string bytes;
};

// The host gives one peer exclusive use of a store. Load the latest
// committed generation. A missing disk is safe only at first creation.
// Save generation one on an empty store, then advance one at a time.
// Atomically replace the image and wait for stable storage. Throw on
// failure. Protect the generation against rollback outside this process.
class Store {
 public:
  virtual ~Store() = default;
  virtual std::optional<Image> Load() = 0;
  virtual void Save(Image image) = 0;

 private:
  friend class Register;
  std::atomic_flag open_ = ATOMIC_FLAG_INIT;
};

// These two refusals leave the peer and any pending call alone.
class Busy final : public std::logic_error {
 public:
  Busy() : std::logic_error("A register call is already pending") {}
};

class NotWriter final : public std::logic_error {
 public:
  NotWriter() : std::logic_error("Only the designated writer can change this sign") {}
};

// Create, use and destroy the register on one host thread. Keep the
// store alive until close.
// Never call back into the register from Load or Save. A failed save
// stops this handle. Reopen from the surviving image. An interrupted
// write can still take effect. A new BeginWrite starts a different call.
class Register {
 public:
  static Register Create(Options options, Store& store);
  static Register Reopen(Options options, Store& store);
  ~Register();

  Register(const Register&) = delete;
  Register& operator=(const Register&) = delete;
  Register(Register&&) noexcept;

  // Each peer can have one pending call and keep serving its neighbors.
  // A second call throws Busy. A write at a reader throws NotWriter.
  // Stop on counter exhaustion. Safety needs no clock.
  [[nodiscard]] Step BeginRead();

  // A sole writer can copy right away. With several writers, query a
  // majority before reserving the new tag. A receipt covers both trips.
  [[nodiscard]] Step BeginWrite(std::string value);

  [[nodiscard]] Step Receive(Peer authenticated_sender, std::string_view bytes);
  [[nodiscard]] Step Retry();  // Resend the same request to missing peers.
  [[nodiscard]] Status GetStatus() const;

 private:
  class State;
  explicit Register(std::unique_ptr<State> state);
  std::unique_ptr<State> state_;
};

}  // namespace quorumkit::abd
