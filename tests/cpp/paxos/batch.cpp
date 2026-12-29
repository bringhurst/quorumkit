#include "batch.hpp"

#include <cassert>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "notebook.hpp"
#include "reader.hpp"

namespace quorumkit::paxos::test {
namespace {

// B starts at sequence seven. Can a restart lose the empty command in
// slot three? Publish the promise at eight and all four votes at nine.
// The lengths and checksums come from Python's struct and zlib.
constexpr char kPromise[] =
    "\0\0\0\x66\0\0\0\013PaxosBatch1"
    "\0\0\0\1g"
    "\0\0\0\0\0\0\0\3\0\0\0\0\0\0\0\2\0\0\0\0\0\0\0\2\0\0\0\0\0\0\0\1"
    "\0\0\0\6till/1"
    "\0\0\0\0\0\0\0\7\0\0\0\0\0\0\0\010"
    "\0\0\0\0\0\0\0\0\0\0\0\6"
    "\0\0\0\0\xd9\xa0\x07\x30";

constexpr char kVotes[] =
    "\0\0\0\x9e\0\0\0\013PaxosBatch1"
    "\0\0\0\1g"
    "\0\0\0\0\0\0\0\3\0\0\0\0\0\0\0\2\0\0\0\0\0\0\0\2\0\0\0\0\0\0\0\1"
    "\0\0\0\6till/1"
    "\0\0\0\0\0\0\0\7\0\0\0\0\0\0\0\011"
    "\0\0\0\4\0\0\0\0\0\0\0\6"
    "\0\0\0\0\0\0\0\2\0"
    "\0\0\0\0\0\0\0\3\1\0\0\0\0"
    "\0\0\0\0\0\0\0\4\2\0\0\0\0\0\0\0\1"
    "\0\0\0\0\0\0\0\5\1\0\0\0\4B\0ob"
    "\0\0\0\0\x91\xf9\x08\x97";

const Options kB{"g", 1, {3, 2, 2}, "till/1"};
const Generation kBase{7, {1, "Alice"}, {4, {{4, {1, Marker{1}}}}}};
const Disk kLive{6, {{2, {6, {}}}, {3, {6, std::string{}}}, {4, {6, Marker{1}}}, {5, {6, std::string("B\0ob", 4)}}}};
const std::string kEight(kPromise, sizeof(kPromise) - 1);
const std::string kNine(kVotes, sizeof(kVotes) - 1);

void Published() {
  assert(journal::EncodePromise(kB, {7, 8}, 6) == kEight);
  assert(journal::EncodeVotes(kB, {7, 9}, kLive, 2, 5) == kNine);

  const auto before = journal::Replay(kB, kBase, 7, {});
  assert(before.number == 7 && before.suffix.promised == 4);

  const auto promised = journal::Replay(kB, kBase, 8, kEight);
  assert(promised.number == 8 && promised.suffix.promised == 6);
  assert(promised.suffix.accepted.size() == 1 && promised.suffix.accepted.at(4).ballot == 1);

  const auto after = journal::Replay(kB, kBase, 9, kEight + kNine);
  assert(after.number == 9 && after.suffix.promised == 6);
  assert(after.checkpoint.cut == 1 && after.checkpoint.state == "Alice");
  assert(after.suffix.accepted.size() == kLive.accepted.size());
  for (const auto& [slot, vote] : kLive.accepted) {
    const auto& found = after.suffix.accepted.at(slot);
    assert(found.ballot == vote.ballot && found.entry == vote.entry);
  }
}

void RejectSegment(std::string_view segment) {
  Reject<std::runtime_error>([&] { journal::Replay(kB, kBase, 9, segment); });
}

// Give the batch a good checksum so the reader has to check its fields.
void Replace(size_t offset, char byte) {
  auto copy = kNine;
  copy.at(offset) = byte;
  const auto checksum = Reader::Checksum(std::string_view(copy).substr(0, copy.size() - 8));
  for (size_t i = 0; i < 8; ++i) {
    copy[copy.size() - 1 - i] = static_cast<char>(checksum >> (i * 8));
  }

  RejectSegment(kEight + copy);
}

void Damage() {
  const auto segment = kEight + kNine;
  for (size_t i = 0; i < segment.size(); ++i) {
    RejectSegment(std::string_view(segment).substr(0, i));
    auto copy = segment;
    copy[i] ^= 1;
    RejectSegment(copy);
  }

  RejectSegment(segment + "x");
  RejectSegment(kEight + kEight);
  RejectSegment(kNine + kEight);
  RejectSegment(kEight + journal::EncodePromise(kB, {7, 9}, 6));
  RejectSegment(kEight + journal::EncodePromise(kB, {7, 9}, 5));
  RejectSegment(kEight + journal::EncodeVotes(kB, {7, 10}, kLive, 2, 5));

  Replace(18, '2');  // Unknown version.
  Replace(23, 'h');  // Wrong group.
  Replace(39, 3);    // Different prepare count.
  Replace(55, 0);    // A's vote.
  Replace(65, '2');  // Wrong application format.
  Replace(73, 6);    // Earlier base.
  Replace(81, 8);    // Repeated sequence.
  Replace(85, 3);    // Extra entry.
  Replace(85, 5);    // Missing entry.
  Replace(93, 5);    // Ballot below the promise.
  Replace(101, 1);   // Closed slot.
  Replace(102, 3);   // Unknown tag.
  Replace(110, 2);   // Duplicate slot.
  Replace(110, 4);   // Skipped slot.
  Replace(132, 0);   // Missing marker origin.
  Replace(132, 7);   // Marker from a later ballot.
  Replace(144, 5);   // Oversized command.
}

void Sparse() {
  const Options plain{"g", 1, {3, 2, 2}};
  const FamilyOptions named{"g", 1, 3, {3, 5, 6}, {3, 5, 6}};
  const Generation base{1, {}, {}};
  const Disk live{6, {{1, {6, Marker{6}}}, {kMaxSlots, {6, "Bob"}}}};

  const auto last = journal::EncodeVotes(named, {1, 2}, live, kMaxSlots, kMaxSlots);
  const auto first = journal::EncodeVotes(named, {1, 3}, live, 1, 1);
  const auto back = journal::Replay(named, base, 3, last + first);
  assert(back.suffix.promised == 6 && back.suffix.accepted.size() == 2);
  assert(std::get<std::string>(back.suffix.accepted.at(kMaxSlots).entry) == "Bob");

  Reject<std::runtime_error>([&] { journal::Replay(plain, base, 3, last + first); });
  const FamilyOptions other{"g", 1, 3, {7}, {1, 2, 4}};
  Reject<std::runtime_error>([&] { journal::Replay(other, base, 3, last + first); });

  auto repeat = journal::EncodeVotes(named, {1, 4}, live, 1, 1);
  Reject<std::runtime_error>([&] { journal::Replay(named, base, 4, last + first + repeat); });
  const Disk conflict{6, {{1, {6, Marker{5}}}}};
  const auto changed = journal::EncodeVotes(named, {1, 4}, conflict, 1, 1);
  Reject<std::runtime_error>([&] { journal::Replay(named, base, 4, last + first + changed); });
}

void Limits() {
  const Generation base{UINT64_MAX - 1, {kLastSlot - 1, "Alice"}, {}};
  const Disk last{UINT64_MAX, {{kLastSlot, {UINT64_MAX, Marker{1}}}}};
  const auto batch = journal::EncodeVotes(kB, {base.number, UINT64_MAX}, last, kLastSlot, kLastSlot);
  const auto back = journal::Replay(kB, base, UINT64_MAX, batch);
  assert(back.number == UINT64_MAX && back.suffix.promised == UINT64_MAX);
  assert(back.suffix.accepted.at(kLastSlot).entry == Entry(Marker{1}));

  Reject<std::runtime_error>([&] { journal::Replay(kB, back, 0, {}); });
  Reject<std::runtime_error>([&] { journal::Replay(kB, {0, {}, {}}, 0, {}); });
  Reject<std::invalid_argument>([] { journal::EncodePromise(kB, {1, 2}, 0); });
  Reject<std::invalid_argument>([] { journal::EncodePromise(kB, {UINT64_MAX, 0}, 1); });
  Reject<std::invalid_argument>([] { journal::EncodePromise(kB, {1, 2 + journal::kMaxBatches}, 1); });
  Reject<std::invalid_argument>([] { journal::EncodeVotes(kB, {7, 8}, kLive, 1, 5); });
  Reject<std::invalid_argument>([] { journal::EncodeVotes(kB, {7, 8}, kLive, 1, kMaxSlots + 1); });

  auto invalid = [](Vote vote) {
    const Disk disk{6, {{2, std::move(vote)}}};
    Reject<std::invalid_argument>([&] { journal::EncodeVotes(kB, {7, 8}, disk, 2, 2); });
  };
  invalid({5, {}});
  invalid({6, Marker{0}});
  invalid({6, Marker{7}});
  invalid({6, std::string(kMaxCommandBytes + 1, 'x')});
}

// A full segment can have room for more bytes. Try one extra promise
// after the last legal sequence. The next write starts a new base.
void LastBatch() {
  const Group group(Options{"g", 0, {1, 1, 1}});
  quorumkit_paxos_cursor current{1, 1, 0};
  std::string segment;
  for (size_t i = 1; i <= journal::kMaxBatches; ++i) {
    auto promise = journal::EncodePromise(group, {1, i + 1}, i);
    assert(promise.size() == 96);
    assert(quorumkit_paxos_plan_save(current, promise.size(), &current));
    segment += promise;
    assert(current.base == 1 && current.sequence == i + 1 && current.bytes == segment.size());
  }

  const auto back = journal::Replay(group, {1, {}, {}}, current.sequence, segment);
  assert(back.suffix.promised == journal::kMaxBatches);
  assert(quorumkit_paxos_plan_save(current, 96, &current));
  assert(current.base == back.number + 1 && current.sequence == current.base && current.bytes == 0);
}

void FullTakeover() {
  // Let any 63 voters prepare or choose. Both tables have 64 rows.
  std::vector<uint64_t> masks;
  for (int bit = 63; bit >= 0; --bit) {
    masks.push_back(~(uint64_t{1} << bit));
  }

  const Group named(
      FamilyOptions{std::string(kMaxGroupBytes, 'g'), 63, 64, masks, masks, std::string(kMaxFormatBytes, 'f')});
  assert(named.overhead == kMaxFamilyOverhead);

  Disk disk{6, {}};
  const std::string command(kMaxCommandBytes, 'x');
  for (Slot slot = 1; slot <= kMaxSlots; ++slot) {
    disk.accepted.emplace_hint(disk.accepted.end(), slot, Vote{6, command});
  }

  const auto batch = journal::EncodeVotes(named, {1, 2}, disk, 1, kMaxSlots);
  assert(batch.size() == journal::EncodePromise(named, {1, 2}, 6).size() + kMaxSlots * (13 + command.size()));
  assert(batch.size() == journal::kMaxBatchBytes);
  disk.accepted.clear();

  quorumkit_paxos_cursor cursor{1, 1, 0};
  assert(quorumkit_paxos_plan_save(cursor, batch.size(), &cursor));
  assert(cursor.bytes == batch.size());
  assert(!quorumkit_paxos_plan_save(cursor, batch.size() + 1, &cursor));
  assert(quorumkit_paxos_plan_save(cursor, batch.size(), &cursor));
  assert(cursor.base == 3 && cursor.sequence == 3 && cursor.bytes == 0);

  const auto back = journal::Replay(named, {1, {}, {}}, 2, batch);
  assert(back.suffix.accepted.size() == kMaxSlots);
  for (const auto& [slot, vote] : back.suffix.accepted) {
    assert(slot >= 1 && slot <= kMaxSlots && vote.ballot == 6 && std::get<std::string>(vote.entry) == command);
  }
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  quorumkit::paxos::test::Published();
  quorumkit::paxos::test::Damage();
  quorumkit::paxos::test::Sparse();
  quorumkit::paxos::test::Limits();
  quorumkit::paxos::test::LastBatch();
  quorumkit::paxos::test::FullTakeover();
}
