#pragma once

#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "quorumkit/paxos/driver.hpp"

namespace quorumkit::paxos::test {

// Keep the most recent complete image. A test can take control of
// publication to cut power just before or after replacing the image.
struct Notebook final : Store {
  std::optional<std::string> image;
  std::function<void(std::string)> publish;

  std::optional<std::string> Load() override { return image; }
  void Save(std::string next) override {
    if (publish) {
      publish(std::move(next));
    } else {
      image = std::move(next);
    }
  }
};

template <class Failure, class Action>
void Reject(Action action) {
  try {
    action();
  } catch (const Failure&) {
    return;
  }
  throw std::logic_error("Expected the driver to reject the call");
}

// Hold onto a Step to duplicate a packet or deliver it after a crash.
template <class Batch>
const std::string& To(const Batch& step, Peer peer, size_t skip = 0) {
  for (const auto& packet : step.outgoing) {
    if (packet.to == peer && skip-- == 0) {
      return packet.bytes;
    }
  }
  throw std::logic_error("Missing packet");
}

}  // namespace quorumkit::paxos::test
