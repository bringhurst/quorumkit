#pragma once

#include <cassert>
#include <functional>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "quorumkit/paxos/driver.hpp"

namespace quorumkit::paxos {

inline bool operator==(const Journal::Contents& a, const Journal::Contents& b) {
  return a.cursor.base == b.cursor.base && a.cursor.sequence == b.cursor.sequence && a.cursor.bytes == b.cursor.bytes &&
         a.base == b.base && a.segment == b.segment;
}

namespace test {

// Did the vote survive? Let a test interrupt the save on either side
// of Commit. Check the cursor against the bytes we actually recorded.
struct Notebook final : paxos::Journal {
  std::optional<Contents> image;
  std::function<void(Update)> publish;

  std::optional<Contents> Load() override { return image; }

  void Seed(uint64_t number, std::string base) { image = Contents{{number, number, 0}, std::move(base), {}}; }

  void Commit(Update update) {
    const auto& next = update.next;
    assert(next.sequence == (image ? image->cursor.sequence + 1 : 1));
    if (update.StartsBase()) {
      assert(next.base == next.sequence);
      Seed(next.base, std::move(update.data));
      return;
    }

    assert(image && image->cursor.base == next.base);
    image->segment.append(update.data);
    assert(image->segment.size() == next.bytes);
    image->cursor = next;
  }

  void Save(Update update) override {
    if (publish) {
      publish(std::move(update));
    } else {
      Commit(std::move(update));
    }
  }
};

// Fast and Ring Paxos replace the record for one drawing.
struct DrawingStore final : Store {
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

}  // namespace test
}  // namespace quorumkit::paxos
