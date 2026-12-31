// Alice lost the reply for payment 41. Can a replacement fee book
// still answer her after every disk at the first office is gone?
#include <array>
#include <charconv>
#include <filesystem>
#include <iostream>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "quorumkit/raft/backup.hpp"
#include "quorumkit/raft/seed.hpp"

namespace {

namespace fs = std::filesystem;
namespace raft = quorumkit::raft;
using Peer = raft::Peer;
constexpr uint64_t kLimit = 256 << 20;
constexpr uint64_t kReserve = 64 << 20;
constexpr auto kFormat = "receipts/1";

// This small book takes two payments. Each row keeps a request number,
// a charge and the reply sent to that caller. Each field fits in one byte.
class Book {
 public:
  unsigned Pay(unsigned request, unsigned fee) {
    for (size_t i = 1; i < bytes_.size(); i += 3) {
      if (request != Byte(i)) continue;
      if (fee != Byte(i + 1)) throw std::runtime_error("Payment number already used");
      return Byte(i + 2);
    }
    if (request > 255 || fee > 255 - total_ || bytes_.front() == 2) throw std::runtime_error("Book full");

    total_ += fee;
    ++bytes_.front();
    bytes_.push_back(static_cast<char>(request));
    bytes_.push_back(static_cast<char>(fee));
    bytes_.push_back(static_cast<char>(total_));
    return total_;
  }

  static Book Decode(std::string_view data) {
    if (data.size() != 7 || data.front() != 2) throw std::runtime_error("Expected two receipts");
    Book book;
    const auto read = [&](size_t offset) { return static_cast<unsigned char>(data[offset]); };
    for (size_t i = 1; i < data.size(); i += 3) {
      if (book.Pay(read(i), read(i + 1)) != read(i + 2)) throw std::runtime_error("Wrong saved reply");
    }

    // The operator knows the two requests for this recovery. Compare
    // both rows to reject a duplicate or a different pair with total 9.
    if (book.bytes_ != data || book.Pay(41, 7) != 7 || book.Pay(42, 2) != 9) {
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

Peer::Options Options(const fs::path& path, std::string group, Book& book) {
  auto apply = [&](const raft::AppliedData& entry) {
    if (entry.data.size() != 2) throw std::runtime_error("Invalid payment");
    book.Pay(static_cast<unsigned char>(entry.data[0]), static_cast<unsigned char>(entry.data[1]));
  };

  auto prepare = [&](const raft::AppliedData& image) {
    auto copy = Book::Decode(image.data);
    return [&, copy = std::move(copy)]() mutable { book = std::move(copy); };
  };
  return {std::move(group), "a", path, apply, prepare, kFormat};
}

void Save(const fs::path& root) {
  raft::Backup job({root / "queue", "district-2026", "morning", "fees", kFormat, 3, kLimit, kReserve});
  Book book;
  {
    auto a = Peer::Create(Options(root / "office", "fees", book), {"a"}, 0);
    const auto now = a.GetStatus().deadline_ms;
    a.Tick(now);
    const auto term = a.GetStatus().term;

    (void)a.Propose(term, "\x29\x07", now);
    const auto last = a.Propose(term, "\x2a\x02", now);
    a.Snapshot(book.Bytes(), now);
    const auto cut = job.Pin(a);
    if (!cut || cut->term != last.term || cut->index != last.index) throw std::runtime_error("Missing image");
    std::cout << "fees at " << cut->index << ", total " << book.Total() << '\n';
  }
  job.Finish();
}

// The worker passes the current and old voters as two counted lists.
// This one-voter source has only A. The recovery key stays with the worker.
int Check(std::span<char*> args) {
  if (args.size() != 7 || std::string_view(args[0]) != "fees" || std::string_view(args[1]) != kFormat ||
      std::string_view(args[2]) != "2" || std::string_view(args[3]) != "3" || std::string_view(args[4]) != "1" ||
      std::string_view(args[5]) != "a" || std::string_view(args[6]) != "0") {
    return 1;
  }

  std::array<char, 7> data;
  if (!std::cin.read(data.data(), data.size()) || std::cin.peek() != EOF || std::cin.bad()) return 1;
  (void)Book::Decode({data.data(), data.size()});
  return 0;
}

std::array<uint8_t, 64> Decision(std::string_view text) {
  std::array<uint8_t, 64> value;
  if (text.size() != 2 * value.size()) throw std::invalid_argument("Expected 128 hex digits");
  for (auto& byte : value) {
    auto end = text.data() + 2;
    const auto [rest, ec] = std::from_chars(text.data(), end, byte, 16);
    if (ec != std::errc{} || rest != end) throw std::invalid_argument("Invalid ticket");
    text.remove_prefix(2);
  }
  return value;
}

void Import(const fs::path& work, std::string_view ticket, raft::SeedMode mode) {
  const raft::SeedOptions options{work, "alice", 5, Decision(ticket), "fees-east", "a", kFormat, kLimit, kReserve};
  const auto receipt = raft::RestoreSeed(options, mode, [](raft::SeedCheck, std::string_view data) {
    auto book = Book::Decode(data);
    return book.Pay(41, 7) == 7 && book.Total() == 9;
  });
  std::cout << receipt.source.group << " at " << receipt.source.position.index << " to " << receipt.target.group
            << " at " << receipt.target.position.index << '\n';
}

void Reopen(const fs::path& work) {
  Book book;
  auto a = Peer::Reopen(Options(work / "seed", "fees-east", book), 0);

  // A local retry check cannot release the service to clients. The
  // approved roster still needs two promotions and a quorum read.
  if (book.Total() != 9 || !a.GetStatus().applied) throw std::runtime_error("Missing fee book");
  const auto reply = book.Pay(41, 7);
  std::cout << "Local reply " << reply << ", total " << book.Total() << '\n';
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) return 2;
  const std::string_view action(argv[1]);
  try {
    if (action == "check-raft-v1") return Check({argv + 2, static_cast<size_t>(argc - 2)});
    if (action == "save" && argc == 3) {
      Save(argv[2]);
    } else if (action == "create" && argc == 4) {
      Import(argv[2], argv[3], raft::SeedMode::kCreate);
    } else if (action == "resume" && argc == 4) {
      Import(argv[2], argv[3], raft::SeedMode::kResume);
    } else if (action == "reopen" && argc == 3) {
      Reopen(argv[2]);
    } else {
      return 2;
    }
  } catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
  }
}
