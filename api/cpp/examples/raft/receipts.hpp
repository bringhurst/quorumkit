// What survives a move? A retry needs the reply for that payment and
// the book needs the sum of every distinct payment through the cut.
#pragma once

#include <filesystem>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "quorumkit/raft/peer.hpp"

namespace registry {

inline constexpr auto kFormat = "receipts/1";

// This small book holds the two original payments and one drill payment.
// Each row has a request number, charge and saved reply, one byte each.
class Book {
 public:
  unsigned Pay(unsigned request, unsigned fee) {
    for (size_t i = 1; i < bytes_.size(); i += 3) {
      if (request != Byte(i)) continue;
      if (fee != Byte(i + 1)) throw std::runtime_error("Payment number already used");
      return Byte(i + 2);
    }
    if (request > 255 || fee > 255 - total_ || bytes_.front() == 3) throw std::runtime_error("Book full");

    total_ += fee;
    ++bytes_.front();
    bytes_.push_back(static_cast<char>(request));
    bytes_.push_back(static_cast<char>(fee));
    bytes_.push_back(static_cast<char>(total_));
    return total_;
  }

  static Book Decode(std::string_view data) {
    const bool original = data.size() == 7 && data.front() == 2;
    const bool after_drill = data.size() == 10 && data.front() == 3;
    if (!original && !after_drill) throw std::runtime_error("Expected two or three receipts");

    Book book;
    const auto read = [&](size_t offset) { return static_cast<unsigned char>(data[offset]); };
    for (size_t i = 1; i < data.size(); i += 3) {
      if (book.Pay(read(i), read(i + 1)) != read(i + 2)) throw std::runtime_error("Wrong saved reply");
    }

    // The operator knows the requests for this recovery. Check the
    // complete rows again after retrying to rule out a missing payment.
    if (book.Pay(41, 7) != 7 || book.Pay(42, 2) != 9 || (after_drill && book.Pay(43, 1) != 10) || book.bytes_ != data) {
      throw std::runtime_error("Unexpected saved results");
    }
    return book;
  }

  const std::string& Bytes() const { return bytes_; }
  unsigned Total() const { return total_; }

 private:
  unsigned Byte(size_t offset) const { return static_cast<unsigned char>(bytes_[offset]); }
  std::string bytes_ = std::string(1, '\0');
  unsigned total_ = 0;
};

inline quorumkit::raft::Peer::Options Options(const std::filesystem::path& path, std::string group, Book& book,
                                              std::string voter = "a") {
  auto apply = [&](const quorumkit::raft::AppliedData& entry) {
    if (entry.data.size() != 2) throw std::runtime_error("Invalid payment");
    book.Pay(static_cast<unsigned char>(entry.data[0]), static_cast<unsigned char>(entry.data[1]));
  };

  auto prepare = [&](const quorumkit::raft::AppliedData& image) {
    auto copy = Book::Decode(image.data);
    return [&, copy = std::move(copy)]() mutable { book = std::move(copy); };
  };
  return {std::move(group), std::move(voter), path, apply, prepare, kFormat};
}

}  // namespace registry
