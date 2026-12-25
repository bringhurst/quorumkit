#include <cassert>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>

#include "records.hpp"

namespace quorumkit::paxos {
namespace {

// B finishes a checkpoint through slot one. It has already promised six
// and saved Steve in slot two. Which of those fields travel with Ada's
// receipt? The last four bytes come from zlib's adler32 on the body and
// its four-byte length. Keep this fixture independent of the writer.
constexpr char kGolden[] =
    "\0\0\0\012PaxosDisk2"
    "\0\0\0\1g"
    "\0\0\0\0\0\0\0\3"
    "\0\0\0\0\0\0\0\2"
    "\0\0\0\0\0\0\0\2"
    "\0\0\0\0\0\0\0\1"
    "\0\0\0\6till/1"
    "\0\0\0\0\0\0\0\7"  // Generation.
    "\0\0\0\0\0\0\0\6"  // Promise.
    "\0\0\0\0\0\0\0\1"  // Cut.
    "\0\0\0\4Ada\0"
    "\0\0\0\1"
    "\0\0\0\0\0\0\0\2"
    "\0\0\0\0\0\0\0\1"
    "\1\0\0\0\5Steve"
    "\0\0\0\x7b"
    "\0\0\0\0\xc1\x21\x0a\x02";

const Options kPeer{"g", 1, {3, 2, 2}};
const std::string_view kImage(kGolden, sizeof(kGolden) - 1);

void Reopen() {
  const Disk live{6, {{1, {1, std::string("Ada")}}, {2, {1, std::string("Steve")}}}};
  const Checkpoint paid{1, std::string("Ada\0", 4)};
  assert(EncodeGeneration(kPeer, "till/1", 7, paid, live) == kImage);
  assert(live.accepted.size() == 2);

  const auto back = RecoverGeneration(kPeer, "till/1", kImage);
  assert(back.number == 7 && back.checkpoint.cut == 1 && back.checkpoint.state == paid.state);
  assert(back.suffix.promised == 6 && back.suffix.accepted.size() == 1);
  const auto& vote = back.suffix.accepted.at(2);
  assert(vote.ballot == 1 && std::get<std::string>(vote.entry) == "Steve");

  const auto closed = EncodeGeneration(kPeer, "till/1", 8, {2, ""}, back.suffix);
  const auto empty = RecoverGeneration(kPeer, "till/1", closed);
  assert(empty.number == 8 && empty.checkpoint.cut == 2 && empty.checkpoint.state.empty());
  assert(empty.suffix.promised == 6 && empty.suffix.accepted.empty());
}

void Reject(std::string_view bytes, const Options& peer = kPeer, std::string_view format = "till/1") {
  try {
    (void)RecoverGeneration(peer, format, bytes);
    assert(false);
  } catch (const std::runtime_error&) {
  }
}

// Try a well-formed checksum on a bad record. Each case changes one
// byte. The checksum alone cannot tell a closed slot from a live vote.
void Replace(size_t offset, char byte, uint32_t checksum) {
  std::string copy(kImage);
  copy.at(offset) = byte;
  for (int i = 0; i < 4; ++i) {
    copy[copy.size() - 1 - i] = static_cast<char>(checksum >> (8 * i));
  }
  Reject(copy);
}

void Damage() {
  for (size_t i = 0; i < kImage.size(); ++i) {
    Reject(kImage.substr(0, i));
    std::string copy(kImage);
    copy[i] ^= 1;
    Reject(copy);
  }
  Reject(std::string(kImage) + "x");
  Reject(kImage, {"g", 0, kPeer.quorum});
  Reject(kImage, {"g", 1, {3, 3, 1}});
  Reject(kImage, {"h", 1, kPeer.quorum});
  Reject(kImage, kPeer, "till/2");
  Reject(EncodeImage(kPeer, {}));
  try {
    (void)Recover(kPeer, kImage);
    assert(false);
  } catch (const std::runtime_error&) {
  }

  Replace(13, '3', 0xc1930a03);  // Unknown disk format.
  Replace(68, 0, 0xbf8409fb);    // Generation zero.
  Replace(76, 0, 0xbfef09fc);    // Vote above the promise.
  Replace(84, 0, 0xc0f60a01);    // State without a cut.
  Replace(104, 1, 0xc10a0a01);   // Vote in a closed slot.
  Replace(102, 1, 0xc13a0a03);   // Slot 65,538 at cut one.
}

void Limits() {
  const std::string format(kMaxFormatBytes, 'f');
  const Checkpoint last{kLastSlot, std::string(kMaxStateBytes, 's')};
  const auto image = EncodeGeneration(kPeer, format, UINT64_MAX, last, {});
  const auto back = RecoverGeneration(kPeer, format, image);
  assert(back.number == UINT64_MAX && back.checkpoint.state == last.state);

  auto invalid = [](std::string_view name, uint64_t number, const Checkpoint& copy) {
    try {
      (void)EncodeGeneration(kPeer, name, number, copy, {});
      assert(false);
    } catch (const std::invalid_argument&) {
    }
  };
  invalid("", 1, {1, ""});
  invalid(format + "x", 1, {});
  invalid(format, 0, {});
  invalid(format, 1, {0, "x"});
  invalid(format, 1, {kLastSlot + 1, ""});
  invalid(format, 1, {1, last.state + "x"});
}

}  // namespace
}  // namespace quorumkit::paxos

int main() {
  quorumkit::paxos::Reopen();
  quorumkit::paxos::Damage();
  quorumkit::paxos::Limits();
}
