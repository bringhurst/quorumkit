// Can a damaged snapshot change the saved total from 7 to 6?
#include "image.hpp"

#include <zlib.h>

#include <cassert>
#include <string>
#include <string_view>

#include "bytes.hpp"

namespace {

using namespace std::string_view_literals;
namespace peer = quorumkit::raft::peer;
using quorumkit::raft::SnapshotMetadata;

// A and B are the current voters. A also belongs to the previous list.
// The final four bytes come from Python's zlib.crc32 over the first 67.
constexpr auto kRecord =
    "QKRI\x01"
    "\0\0\0\4fees\0\0\0\5sum/1"
    "\0\0\0\0\0\0\0\3\0\0\0\0\0\0\0\2"
    "\0\0\0\2\0\0\0\1a\0\0\0\1b"
    "\0\0\0\1\0\0\0\1a"
    "\0\0\0\2\0\7\xda\x6b\x87\xc5"sv;

void Reject(std::string_view bytes) {
  try {
    (void)peer::ReadImage(bytes);
    assert(false);
  } catch (const peer::InvalidPacket&) {
  }
}

// Give a malformed body its own correct checksum. The decoder still
// needs to check every count, both voter lists and the entire state.
void RejectBody(std::string body) {
  const auto crc = crc32_z(0, reinterpret_cast<const Bytef*>(body.data()), body.size());
  for (int shift = 24; shift >= 0; shift -= 8) {
    body.push_back(static_cast<char>((crc >> shift) & 0xff));
  }
  Reject(body);
}

void ReadRecord() {
  const SnapshotMetadata cut{.position = {3, 2}, .voters = {{"a", "b"}, {"a"}}};
  const auto encoded = peer::WriteImage("fees", "sum/1", cut, "\0\7"sv);
  assert(encoded == kRecord);
  const auto image = peer::ReadImage(encoded);
  assert(image.group == "fees" && image.format == "sum/1");
  assert(image.snapshot.position.term == 3 && image.snapshot.position.index == 2);
  assert(image.snapshot.voters.peers == cut.voters.peers && image.snapshot.voters.old_peers == cut.voters.old_peers);
  assert(image.state == "\0\7"sv);

  const auto empty = peer::WriteImage("fees", "sum/1", cut, {});
  assert(peer::ReadImage(empty).state.empty());
  for (size_t i = 0; i < encoded.size(); ++i) {
    Reject(kRecord.substr(0, i));
    auto changed = encoded;
    changed[i] ^= 1;
    Reject(changed);
  }
  Reject(encoded + "x");
}

void CheckFields() {
  const std::string body(kRecord.substr(0, kRecord.size() - 4));
  RejectBody(body + "x");
  RejectBody(body.substr(22));  // Unversioned position, voters and state.
  for (size_t index : {0, 4, 8, 17, 29, 37, 41, 46, 51, 55, 60, 64}) {
    auto damaged = body;
    damaged[index] = 0;
    RejectBody(damaged);
  }

  auto duplicate = body;
  duplicate[51] = 'a';
  RejectBody(duplicate);
}

}  // namespace

int main() {
  ReadRecord();
  CheckFields();
}
