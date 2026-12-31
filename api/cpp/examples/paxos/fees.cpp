// Bob paid 7 and lost his reply. Can he recover 7 after a checkpoint,
// a second charge and a restart? One office owns this Paxos group.
#include <cstdint>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

#include "quorumkit/paxos/driver.hpp"

namespace {

using quorumkit::paxos::CheckpointCopy;
using quorumkit::paxos::Driver;
using quorumkit::paxos::MemoryJournal;
using quorumkit::paxos::Options;

// fees/1 has one caller. Each row holds a request number, the charge
// and the total just after it, one byte each. Keep rows in payment order
// for the life of the book. No request can take the total above 255.
class Book {
 public:
  unsigned Total() const { return rows_.empty() ? 0 : static_cast<uint8_t>(rows_.back()); }

  std::optional<unsigned> Apply(std::string_view command) {
    if (command.size() != 2) {
      throw std::runtime_error("Expected a request number and an amount");
    }

    for (size_t i = 0; i < rows_.size(); i += 3) {
      if (rows_[i] == command[0]) {
        if (rows_[i + 1] != command[1]) {
          return std::nullopt;
        }
        return static_cast<uint8_t>(rows_[i + 2]);
      }
    }

    const unsigned next = Total() + static_cast<uint8_t>(command[1]);
    if (next > 255) {
      return std::nullopt;
    }
    rows_.append(command);
    rows_.push_back(static_cast<char>(next));
    return next;
  }

  const std::string& Bytes() const { return rows_; }

  static Book Restore(std::string_view bytes) {
    Book book;
    // Rebuild the totals and reject duplicate rows or a torn last row.
    for (size_t i = 0; i < bytes.size(); i += 3) {
      if (bytes.size() - i < 3 || !book.Apply(bytes.substr(i, 2))) {
        throw std::runtime_error("Invalid payment");
      }
    }
    if (book.Bytes() != bytes) {
      throw std::runtime_error("Invalid saved results");
    }
    return book;
  }

 private:
  std::string rows_;
};

}  // namespace

int main() {
  const Options fees{"fees", 0, {1, 1, 1}, "fees/1"};
  const std::string first{41, 7};
  const std::string second{42, 2};
  MemoryJournal disk;
  std::optional<CheckpointCopy> pinned;
  {
    auto a = Driver::Create(fees, disk);
    (void)a.Prepare();
    Book book;
    (void)book.Apply(a.Submit(first).ready.at(0).command.value());  // Lose the reply.
    const auto before = a.GetStatus();
    a.SaveCheckpoint({before.delivered, book.Bytes()});
    pinned = a.PinCheckpoint(1);
    const auto saved = a.GetStatus();
    std::cout << "Cut " << saved.cut << ", slots left " << before.Headroom().value() << " -> "
              << saved.Headroom().value() << '\n';
    (void)book.Apply(a.Submit(second).ready.at(0).command.value());
  }

  // Recover the prefix first. The next ballot recovers the second fee
  // from the vote that survived above the cut.
  auto a = Driver::Reopen(fees, disk);
  auto book = Book::Restore(a.GetCheckpoint().value().state);
  const auto suffix = a.Prepare();
  if (suffix.ready.size() != 1 || suffix.ready.front().slot != 2 || suffix.ready.front().command != second) {
    throw std::runtime_error("Expected the second charge in slot 2");
  }
  (void)book.Apply(suffix.ready.front().command.value());

  const auto retry = book.Apply(a.Submit(first).ready.at(0).command.value());
  const auto conflict = book.Apply(a.Submit(std::string{41, 8}).ready.at(0).command.value());
  if (retry != 7 || book.Total() != 9 || conflict) {
    throw std::runtime_error("Retry changed the fee book");
  }
  std::cout << "Request 41: " << retry.value() << ", total " << book.Total() << '\n';

  // The directory of groups assigns a fresh instance name to each book.
  // This one keeps every saved result from slot 1 through the selected cut.
  a.SaveCheckpoint({a.GetStatus().delivered, book.Bytes()});
  const auto bytes = pinned.value().Encode("district-2026", 1);
  const auto saved = CheckpointCopy::Read(fees, "district-2026", bytes);
  auto earlier = Book::Restore(saved.state);
  if (saved.cut != 1 || saved.results_from != 1 || earlier.Apply(first) != 7 || earlier.Total() != 7) {
    throw std::runtime_error("Wrong offline receipt");
  }
  std::cout << "Pinned slot " << saved.cut << ", total " << earlier.Total() << '\n';
}
