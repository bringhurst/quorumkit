#pragma once

#include <cstddef>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>

#include "quorumkit/paxos/journal.hpp"

namespace quorumkit::paxos {

// What did the driver hand to the disk? Keep setup and recovery out of
// the count. A takeover can publish several updates before it replies.
struct CountingJournal final : Journal {
  std::optional<Contents> image;
  size_t written = 0;
  size_t saves = 0;

  CountingJournal() = default;
  explicit CountingJournal(std::string base) : image(Contents{{1, 1, 0}, std::move(base), {}}) {}

  std::optional<Contents> Load() override { return image; }

  void Save(Update update) override {
    ++saves;
    written += update.data.size();

    if (update.StartsBase()) {
      image = Contents{update.next, std::move(update.data), {}};
      return;
    }

    auto& disk = image.value();
    disk.segment.append(update.data);
    if (disk.cursor.base != update.next.base || disk.cursor.sequence + 1 != update.next.sequence ||
        disk.segment.size() != update.next.bytes) {
      throw std::logic_error("Gap in the Paxos journal");
    }

    disk.cursor = update.next;
  }
};

}  // namespace quorumkit::paxos
