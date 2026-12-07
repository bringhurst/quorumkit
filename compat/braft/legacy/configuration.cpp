#include <braft/configuration.h>
#include <butil/string_splitter.h>

#include <ostream>
#include <string_view>

#include "peer_id.hpp"

namespace braft {

int Configuration::parse_from(butil::StringPiece text) {
  reset();
  if (text.empty()) {
    return 0;
  }

  for (butil::StringSplitter field(text.begin(), text.end(), ','); field; ++field) {
    const auto peer = quorumkit::braft::legacy::DecodePeerId(std::string_view(field.field(), field.length()), true);
    if (!peer) {
      return -1;
    }

    add_peer(*peer);
  }

  return 0;
}

std::ostream& operator<<(std::ostream& os, const Configuration& configuration) {
  const char* separator = "";
  for (const auto& peer : configuration) {
    os << separator << peer;
    separator = ",";
  }

  return os;
}

}  // namespace braft
