// Can a receiver tell which job and part it just opened? Bind each
// encrypted object to its exact archive name and recovery key reference.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <string_view>

#include "destination.hpp"

namespace quorumkit::backup {

// The recovery owner keeps the key outside the queue. Borrow it only
// during an operation. The reference identifies a key after rotation.
struct Protection {
  std::string_view reference;
  std::span<const unsigned char, 32> key;
};

using Digest = std::array<unsigned char, 64>;
Digest Hash(std::string_view bytes);

// Each seal uses a fresh nonce. Save the returned bytes before sending
// them. A retry must use that same object even after a restart.
inline constexpr size_t kOverhead = 5 + 12 + 16;
std::string Seal(const Key& name, Protection protection, std::string_view plaintext);
std::string Unseal(const Key& name, Protection protection, std::string_view object);

}  // namespace quorumkit::backup
