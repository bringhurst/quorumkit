#pragma once

#include <optional>
#include <string>
#include <utility>

#include "quorumkit/paxos/driver.hpp"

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

}  // namespace quorumkit::paxos::java
