#pragma once

#include <functional>
#include <optional>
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

}  // namespace quorumkit::paxos::test
