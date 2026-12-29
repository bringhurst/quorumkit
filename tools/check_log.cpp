// Check two committed readings from standard input. The adapter handles
// text and hex. The SDK decides whether the observed prefixes agree.
#include <charconv>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "quorumkit/history.hpp"

namespace {
using namespace quorumkit::history;

struct Observation {
  uint64_t log;
  uint64_t reader;
  uint64_t base;
  std::vector<std::string> prior;
  std::vector<std::string> records;

  Reading View() const { return {log, reader, records, base, prior}; }
};

// Check for trailing characters and overflow. A negative offset would
// otherwise look like a request for a very long missing prefix.
uint64_t Number(std::string_view text, int base) {
  uint64_t value;
  const auto end = text.data() + text.size();
  const auto [next, error] = std::from_chars(text.data(), end, value, base);
  if (error != std::errc() || next != end) {
    throw std::invalid_argument(base == 10 ? "expected an unsigned decimal integer" : "expected a hex byte");
  }

  return value;
}

std::string Decode(std::string_view text) {
  if (text == "-") {
    return {};
  }
  if (text.size() % 2) {
    throw std::invalid_argument("expected two hex digits per byte");
  }

  std::string result;
  result.reserve(text.size() / 2);
  for (size_t i = 0; i < text.size(); i += 2) {
    result.push_back(static_cast<char>(Number(text.substr(i, 2), 16)));
  }

  return result;
}

std::string Encode(std::string_view bytes) {
  if (bytes.empty()) {
    return "-";
  }

  constexpr std::string_view digits = "0123456789abcdef";
  std::string text;
  for (unsigned char value : bytes) {
    text.push_back(digits[value >> 4]);
    text.push_back(digits[value & 15]);
  }

  return text;
}

Observation Parse(const std::string& line) {
  std::istringstream fields(line);
  std::string log, reader, base;
  if (!(fields >> log >> reader >> base)) {
    throw std::invalid_argument("expected log, reader and base");
  }

  // The separator distinguishes a missing prefix from an empty suffix.
  Observation result{Number(log, 10), Number(reader, 10), Number(base, 10), {}, {}};
  std::string token;
  while (fields >> token && token != "|") {
    result.prior.push_back(Decode(token));
  }
  if (token != "|") {
    throw std::invalid_argument("expected | before the first record");
  }

  while (fields >> token) {
    result.records.push_back(Decode(token));
  }

  return result;
}

int Report(const Verdict& result) {
  if (const auto* ok = std::get_if<Agreement>(&result)) {
    std::cout << "agree on [0," << ok->length << ")\n";
    return 0;
  }

  if (const auto* conflict = std::get_if<Conflict>(&result)) {
    std::cout << "conflict at offset " << conflict->offset << ": reader " << conflict->first << " = "
              << Encode(conflict->left) << ", reader " << conflict->second << " = " << Encode(conflict->right) << '\n';
    return 1;
  }

  const auto& gap = std::get<MissingPrefix>(result);
  std::cout << "incomplete: reader " << gap.reader << " needs [0," << gap.length << ")\n";
  return 2;
}
}  // namespace

int main(int argc, char** argv) {
  if (argc != 1) {
    std::cerr << "Usage: quorumkit-check-log < recording\n"
                 "Give two lines: log reader base [prior hex records] | [hex records]\n"
                 "Use - for an empty record.\n";
    return argc == 2 && std::string_view(argv[1]) == "--help" ? 0 : 3;
  }

  try {
    std::string first, second, extra;
    if (!std::getline(std::cin, first) || !std::getline(std::cin, second) || std::getline(std::cin, extra) ||
        !std::cin.eof() || std::cin.bad()) {
      throw std::invalid_argument("expected exactly two readings");
    }

    const auto left = Parse(first);
    const auto right = Parse(second);
    return Report(CheckLog(left.View(), right.View()));
  } catch (const std::exception& error) {
    std::cerr << "quorumkit-check-log: " << error.what() << '\n';
    return 3;
  }
}
