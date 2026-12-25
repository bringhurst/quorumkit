#pragma once

#include <algorithm>
#include <charconv>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace quorumkit::paxos::test {

// Did the schedule change or did B write different bytes? A line is
// either an input to the host or a prediction about its next output.
// Check each prediction before using the output to drive another peer.
using Lines = std::vector<std::string>;

class Mismatch : public std::runtime_error {
 public:
  using std::runtime_error::runtime_error;
};

inline uint64_t Number(std::string_view text) {
  uint64_t number;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), number);
  if (error != std::errc{} || end != text.data() + text.size()) {
    throw Mismatch("Expected an unsigned number: " + std::string(text));
  }
  return number;
}

inline std::string Hex(std::string_view bytes) {
  constexpr char digits[] = "0123456789abcdef";
  std::string result;
  result.reserve(2 * bytes.size());
  for (unsigned char byte : bytes) {
    result.push_back(digits[byte >> 4]);
    result.push_back(digits[byte & 15]);
  }
  return result;
}

// A recording appends to a fresh journal. A replay consumes a read-only
// journal. The caller can keep the partial recording if a check fails.
class Journal {
 public:
  explicit Journal(Lines* output) : output_(output) {}
  explicit Journal(const Lines& input) : input_(&input) {}

  // Reduction reads only decisions and writes fresh predictions.
  Journal(const Lines& inputs, Lines* output) : output_(output), input_(&inputs) {}

  bool Recording() const { return input_ == nullptr; }

  bool Next(std::string_view prefix) const {
    return !Recording() && cursor_ < input_->size() && (*input_)[cursor_].starts_with(prefix);
  }

  void Expect(std::string line) {
    if (output_) {
      output_->push_back(std::move(line));
      return;
    }

    const auto& expected = Peek();
    if (line != expected) {
      const auto offset =
          std::mismatch(line.begin(), line.end(), expected.begin(), expected.end()).first - line.begin();
      Fail("first difference at column " + std::to_string(offset + 1) + ", expected '" + expected.substr(0, 80) +
           "', got '" + line.substr(0, 80) + "'");
    }
    ++cursor_;
  }

  std::string_view Take(std::string_view prefix) {
    if (!Next(prefix)) {
      Fail("expected " + std::string(prefix) + ", got '" + Peek().substr(0, 80) + "'");
    }
    if (output_) {
      output_->push_back(Peek());
    }
    return std::string_view((*input_)[cursor_++]).substr(prefix.size());
  }

  uint64_t TakeNumber(std::string_view prefix) {
    const auto text = Take(prefix);
    try {
      return Number(text);
    } catch (const Mismatch& error) {
      throw Mismatch("Replay line " + std::to_string(cursor_) + ": " + error.what());
    }
  }

  std::string TakeBytes(std::string_view prefix) {
    const auto hex = Take(prefix);
    if (hex.size() % 2 != 0) {
      BadBytes();
    }

    std::string bytes;
    for (size_t i = 0; i < hex.size(); i += 2) {
      unsigned value;
      const auto* first = hex.data() + i;
      const auto [end, error] = std::from_chars(first, first + 2, value, 16);
      if (error != std::errc{} || end != first + 2) {
        BadBytes();
      }
      bytes.push_back(static_cast<char>(value));
    }
    return bytes;
  }

  void Finish() {
    Expect("end");
    if (!Recording() && cursor_ != input_->size()) {
      Fail("trailing data");
    }
  }

 private:
  const std::string& Peek() const {
    if (cursor_ >= input_->size()) {
      Fail("unexpected end of file");
    }
    return (*input_)[cursor_];
  }

  [[noreturn]] void Fail(const std::string& problem) const {
    throw Mismatch("Replay line " + std::to_string(cursor_ + 1) + ": " + problem);
  }

  [[noreturn]] void BadBytes() const { throw Mismatch("Replay line " + std::to_string(cursor_) + ": invalid bytes"); }

  Lines* output_ = nullptr;
  const Lines* input_ = nullptr;
  size_t cursor_ = 0;
};

}  // namespace quorumkit::paxos::test
