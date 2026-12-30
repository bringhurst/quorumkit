#include "profile.hpp"

#include <algorithm>
#include <cstdint>

#include "../peer_ids.hpp"

namespace quorumkit::raft::peer {

// Will two hosts read the same voter name? Check the UTF-8 byte ranges
// in RFC 3629 §4. A decoder that replaces a bad byte can merge two IDs.
bool ValidName(std::string_view name) {
  if (name.empty() || name.size() > kName) {
    return false;
  }

  for (size_t i = 0; i < name.size();) {
    const uint8_t first = name[i++];
    if (first == 0) {
      return false;
    }
    if (first < 0x80) {
      continue;
    }
    if (first < 0xc2 || first > 0xf4) {
      return false;
    }

    const size_t more = first < 0xe0 ? 1 : first < 0xf0 ? 2 : 3;
    if (more > name.size() - i) {
      return false;
    }

    // The second byte rules out overlong encodings, UTF-16 surrogates
    // and values above U+10FFFF. All remaining bytes start with 10.
    const uint8_t second = name[i];
    if ((first == 0xe0 && second < 0xa0) || (first == 0xed && second > 0x9f) || (first == 0xf0 && second < 0x90) ||
        (first == 0xf4 && second > 0x8f)) {
      return false;
    }
    for (size_t j = 0; j < more; ++j) {
      if ((name[i++] & 0xc0) != 0x80) {
        return false;
      }
    }
  }

  return true;
}

bool ValidRoster(std::span<const std::string> voters) {
  return voters.size() <= kVoters && std::ranges::all_of(voters, ValidName) && detail::ValidPeers(voters);
}

}  // namespace quorumkit::raft::peer
