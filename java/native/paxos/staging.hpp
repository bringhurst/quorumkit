#pragma once

#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "quorumkit/paxos/driver.hpp"
#include "record_io.hpp"

namespace quorumkit::paxos::java {

// What if Java cannot save the promise? Stage the final disk image with
// the reply. Java saves it before publishing any decision or packet. A
// failed write closes the handle, so no later call can use that promise.
class Staging final : public Store {
 public:
  std::optional<std::string> Load() override { return std::exchange(image, std::nullopt); }
  void Save(std::string next) override { image = std::move(next); }

  std::optional<std::string> image;
};

// One slot gives the application at most one command. The driver
// writes any protocol progress before these fields.
inline void WriteDrawing(bytes::Writer& out, const std::vector<Decision>& ready, const std::vector<Packet>& outgoing) {
  out.Count(ready.size());
  for (const auto& decision : ready) {
    out.Long(decision.slot);
    out.Bytes(decision.command.value());
  }

  out.Count(outgoing.size());
  for (const auto& packet : outgoing) {
    out.Byte(packet.to);
    out.Bytes(packet.bytes);
  }
}

}  // namespace quorumkit::paxos::java
