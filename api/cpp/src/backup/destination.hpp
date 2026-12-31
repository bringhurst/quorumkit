// A lost reply may mean that the archive already has this part. Read
// the exact key before deciding whether to send the same bytes again.
#pragma once

#include <chrono>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <string_view>

namespace quorumkit::backup {

struct Key {
  std::string instance;
  std::string job;
  std::optional<uint32_t> part;  // Zero-based. No part names the manifest.
};

void ValidateKey(const Key& key, uint64_t length);

struct Deadline {
  using Clock = std::chrono::steady_clock;
  Clock::time_point end;
  std::stop_token stop{};

  void Check() const;
};

enum class Creation { kCreated, kExists, kUnknown };

// Sources fill the entire span at the requested offset or throw. Sinks
// borrow a chunk until they return. Only a complete Open verifies length.
using SourceRead = std::function<void(uint64_t, std::span<char>)>;
using Sink = std::function<void(std::span<const char>)>;

class Destination {
 public:
  virtual ~Destination() = default;
  [[nodiscard]] virtual Creation Create(const Key& key, uint64_t length, const SourceRead& read, Deadline deadline) = 0;
  virtual void Open(const Key& key, uint64_t length, const Sink& write, Deadline deadline) = 0;
};

// Provision the destination separately. It must support durable file
// and directory syncs and atomic rename without replacement.
std::unique_ptr<Destination> Directory(const std::filesystem::path& root);

// Verify every create by reading the exact key, including a lost reply.
// Callers keep the exact bytes until the recovery receipt is durable.
void StoreExact(Destination& destination, const Key& key, std::string_view bytes, Deadline deadline);

}  // namespace quorumkit::backup
