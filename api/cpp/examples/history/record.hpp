// Save the committed readings on stdout for quorumkit-check-log.
#ifndef QUORUMKIT_EXAMPLES_HISTORY_RECORD_HPP_
#define QUORUMKIT_EXAMPLES_HISTORY_RECORD_HPP_

#include <iostream>
#include <string_view>

#include "quorumkit/history.hpp"

namespace registry {

// Hex keeps the exact bytes. Each space starts another record, even when
// the record contains no bytes. A reader's archive goes before the bar.
inline void Records(std::span<const std::string> records) {
  constexpr std::string_view digits = "0123456789abcdef";
  for (const auto& record : records) {
    std::cout << ' ';
    if (record.empty()) {
      std::cout << '-';
    }

    for (unsigned char byte : record) {
      std::cout << digits[byte >> 4] << digits[byte & 15];
    }
  }
}

inline void Record(const quorumkit::history::Reading& reading) {
  std::cout << reading.log << ' ' << reading.reader << ' ' << reading.base;
  Records(reading.prior);
  std::cout << " |";
  Records(reading.records);
  std::cout << '\n';
}

}  // namespace registry

#endif
