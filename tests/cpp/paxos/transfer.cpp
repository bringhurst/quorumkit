#include "transfer.hpp"

#include <bit>
#include <cassert>
#include <cstdint>
#include <stdexcept>
#include <string>
#include <variant>

#include "pages.hpp"

namespace quorumkit::paxos {
namespace {

// B sends Alice's receipts to C at ballot three. Replace B's disk and
// lose a reply while C waits for the second page. Can C still finish
// with exactly the bytes B offered in its promise?
const Options kB{"fees", 1, {3, 2, 2}};
const Options kC{"fees", 2, kB.quorum};

Chunk RoundTrip(const Pinned& source, Fetch request) {
  const auto wire = EncodeTransfer(kC, "till/1", request);
  const auto received = DecodeTransfer(kB, "till/1", 2, wire);
  const auto reply = source.Read(std::get<Fetch>(received.value()));
  const auto bytes = EncodeTransfer(kB, "till/1", reply.value());
  return std::get<Chunk>(DecodeTransfer(kC, "till/1", 1, bytes).value());
}

void PromisedCopy() {
  const Pinned till(1, 3, 21, Frozen({1, "Alice"}));
  Message offer{Kind::kPromise, 3};
  const auto first = EncodeMessage(kB, offer, "till/1");
  assert(!DecodeMessage(kC, 1, first, "till/1").value().copy);
  assert(!DecodeMessage(kC, 1, first));
  assert(!DecodeMessage(kC, 1, EncodeMessage(kB, offer), "till/1"));

  offer.copy = till.Id();
  offer.votes.emplace(2, Vote{1, Marker{1}});
  const auto packet = EncodeMessage(kB, offer, "till/1");
  assert(!DecodeMessage(kC, 1, packet, "till/2"));
  assert(!DecodeMessage(kC, 0, packet, "till/1"));
  for (size_t n = 0; n < packet.size(); ++n) {
    assert(!DecodeMessage(kC, 1, packet.substr(0, n), "till/1"));
  }

  const auto promise = DecodeMessage(kC, 1, packet, "till/1").value();
  assert(promise.copy == till.Id());
  assert(std::get<Marker>(promise.votes.at(2).entry).origin == 1);
  Download copy(promise.copy.value());
  assert(copy.Receive(RoundTrip(till, copy.Next().value())).value().state == "Alice");

  auto reject = [&] { assert(!DecodeMessage(kC, 1, EncodeMessage(kB, offer, "till/1"), "till/1")); };
  offer.copy->generation = 0;
  reject();
  offer.copy = till.Id();
  offer.copy->size = kMaxStateBytes + 1;
  reject();
  offer.copy = till.Id();
  offer.copy->cut = 2;  // The promise also reports a vote in this slot.
  reject();
  offer.votes.clear();
  offer.copy->cut = kLastSlot + 1;
  reject();

  offer.copy->cut = kMaxSlots;
  offer.votes.emplace(2 * kMaxSlots + 1, Vote{1, Marker{1}});
  reject();
}

void VotePages() {
  // A gap after slot 257 costs no room in the first page. The next
  // request names 257 and the second page contains only slot 300.
  const std::string format(kMaxFormatBytes, 'f');
  const Options b{std::string(kMaxGroupBytes, 'g'), 1, kB.quorum, format};
  const Options c{b.group, 2, kB.quorum, format};
  const Pinned state(1, 3, 7, Frozen({1, "Alice"}));
  PinnedVotes pin{3, {}, state.Id()};
  for (Slot slot = 2; slot <= 257; ++slot) {
    pin.votes.emplace(slot, Vote{1, std::string(kMaxCommandBytes, 's')});
  }
  pin.votes.emplace(300, Vote{2, Marker{2}});
  assert(!pin.Read(6, 0) && !pin.Read(3, 258) && !pin.Read(3, 300));

  auto first = pin.Read(3, 0).value();
  const auto packet = EncodeMessage(b, first, format);
  assert(packet.size() == kMaxCheckpointPacketBytes);
  const auto reply = DecodeMessage(c, 1, packet, format).value();
  assert(reply.votes.size() == 256 && reply.last == 300);
  assert(!DecodeMessage(c, 1, packet + "x", format));
  assert(!DecodeMessage(c, 1, EncodeMessage(b, first)));
  first.votes.erase(2);
  assert(!DecodeMessage(c, 1, EncodeMessage(b, first, format), format));

  const auto request = EncodeMessage(c, {Kind::kFetchVotes, 3, 257}, format);
  assert(DecodeMessage(b, 2, request, format).value().slot == 257);
  assert(!DecodeMessage(b, 0, request, format));
  assert(!DecodeMessage(b, 2, EncodeMessage(c, {Kind::kFetchVotes, 6, 0}, format), format));
  assert(!DecodeMessage(b, 2, EncodeMessage(c, {Kind::kFetchVotes, 4, 257}, format), format));

  const auto tail = pin.Read(3, 257).value();
  Row row{reply.votes, reply.copy, reply.last};
  assert(row.More());
  auto wrong = tail;
  wrong.slot = 258;
  assert(!row.Append(wrong));
  wrong = tail;
  wrong.copy->generation++;
  assert(!row.Append(wrong));
  wrong = tail;
  wrong.last = 301;
  assert(!row.Append(wrong));
  assert(!DecodeMessage(c, 1, EncodeMessage(b, wrong, format), format));
  assert(row.Append(tail) && !row.More() && !row.Append(tail));
  assert(std::get<Marker>(row.votes.at(300).entry).origin == 2);
}

// Fill both tables with triples that include peer 63. A different
// final triple changes the policy even when the header size stays put.
void LongestPolicy() {
  std::vector<uint64_t> triples;
  for (uint64_t pair = 3; triples.size() < 65; ++pair) {
    if (std::popcount(pair) == 2) {
      triples.push_back((uint64_t{1} << 63) | pair);
    }
  }
  const auto extra = triples.back();
  triples.pop_back();

  const std::string format(kMaxFormatBytes, 'f');
  FamilyOptions options{std::string(kMaxGroupBytes, 'g'), 1, 64, triples, triples, format};
  const Group source(options);
  options.peer = 63;
  const Group target(options);
  assert(source.overhead == kMaxFamilyOverhead);

  const Pinned state(1, 64, 7, Frozen({1, std::string(kChunkBytes, 'a')}));
  PinnedVotes pin{64, {}, state.Id()};
  for (Slot slot = 2; slot <= kSendWindow + 2; ++slot) {
    pin.votes.emplace(slot, Vote{1, std::string(kMaxCommandBytes, 's')});
  }

  const auto page = EncodeMessage(source, pin.Read(64, 0).value(), format);
  assert(page.size() == kMaxCheckpointPacketBytes + kMaxFamilyOverhead);
  assert(DecodeMessage(target, 1, page, format).value().votes.size() == kSendWindow);
  const auto chunk = EncodeTransfer(source, format, state.Read({state.Id(), 0}).value());
  assert(DecodeTransfer(target, format, 1, chunk));

  options.prepares.back() = extra;
  const Group other(options);
  assert(!DecodeMessage(other, 1, page, format));
  assert(!DecodeTransfer(other, format, 1, chunk));
}

void LearnerRequests() {
  Message missing{Kind::kMissing, 0, 1};
  missing.last = kSendWindow;
  const auto wire = EncodeMessage(kC, missing);
  const auto gap = DecodeMessage(kB, 2, wire).value();
  assert(gap.slot == 1 && gap.last == kSendWindow);
  assert(!DecodeMessage(kB, 0, wire));
  assert(!DecodeMessage(kB, 2, wire + "x"));
  assert(!DecodeMessage(kB, 2, wire, "till/1"));
  for (size_t n = 0; n < wire.size(); ++n) {
    assert(!DecodeMessage(kB, 2, wire.substr(0, n)));
  }

  missing.last = kSendWindow + 1;
  assert(!DecodeMessage(kB, 2, EncodeMessage(kC, missing)));
  missing.slot = 0;
  missing.last = 1;
  assert(!DecodeMessage(kB, 2, EncodeMessage(kC, missing)));
  missing.slot = 2;
  assert(!DecodeMessage(kB, 2, EncodeMessage(kC, missing)));
  missing.slot = 1;
  missing.ballot = 3;
  assert(!DecodeMessage(kB, 2, EncodeMessage(kC, missing)));

  Message offer{Kind::kOffer, 2};
  assert(!DecodeMessage(kC, 1, EncodeMessage(kB, offer, "till/1"), "till/1"));
  const Pinned till(1, 2, 5, Frozen({kLastSlot, "Alice"}));
  offer.copy = till.Id();
  const auto packet = EncodeMessage(kB, offer, "till/1");
  assert(DecodeMessage(kC, 1, packet, "till/1").value().copy == till.Id());
  assert(!DecodeMessage(kC, 0, packet, "till/1"));
  assert(!DecodeMessage(kC, 1, packet, "till/2"));
  assert(!DecodeMessage(kC, 1, EncodeMessage(kB, offer)));
  offer.ballot = 3;  // C owns this ballot. B cannot offer it to C.
  assert(!DecodeMessage(kC, 1, EncodeMessage(kB, offer, "till/1"), "till/1"));
}

void ReplaceDuringTransfer() {
  std::string receipts(2 * kChunkBytes + 1, 'a');
  receipts[kChunkBytes] = '\0';
  receipts.back() = 'z';
  Frozen disk({12, receipts});
  const Pinned first(1, 3, 21, disk);
  Download copy(first.Id());
  const auto page = RoundTrip(first, copy.Next().value());
  assert(!copy.Receive(page));

  disk = Frozen({14, std::string(receipts.size(), 'b')});
  const Pinned newer(1, 3, 22, disk);
  const auto second = copy.Next().value();
  assert(second.offset == kChunkBytes && !newer.Read(second));
  assert(!copy.Receive(page));
  assert(!copy.Receive(RoundTrip(first, {first.Id(), 2 * kChunkBytes})));
  assert(!copy.Receive(RoundTrip(newer, {newer.Id(), kChunkBytes})));
  assert(copy.Next() == second);

  (void)RoundTrip(first, second);  // Lose the reply and repeat the request.
  assert(!copy.Receive(RoundTrip(first, copy.Next().value())));
  const auto last = RoundTrip(first, copy.Next().value());
  assert(last.bytes == "z");
  const auto saved = copy.Receive(last);
  assert(saved && saved->cut == 12 && saved->state == receipts);
  assert(!copy.Next() && !copy.Receive(last));
}

void ChangeBallot() {
  const Frozen till({4, std::string(kChunkBytes + 1, 'a')});
  const Frozen shared = till;
  assert(&shared.Get() == &till.Get());

  const Pinned first(1, 3, 7, till);
  Download old(first.Id());
  assert(!old.Receive(RoundTrip(first, old.Next().value())));
  const auto late = RoundTrip(first, old.Next().value());

  // C tries again at ballot six. The saved state happens to be the same.
  const Pinned second(1, 6, 8, shared);
  assert(first.Id().checksum == second.Id().checksum);
  Download current(second.Id());
  assert(!current.Receive(RoundTrip(second, current.Next().value())));
  assert(!current.Receive(late));
  assert(current.Next().value().offset == kChunkBytes);
  assert(current.Receive(RoundTrip(second, current.Next().value())).value().state == till.Get().state);
}

void Damage() {
  const Pinned source(1, 3, 21, Frozen({1, "Alice"}));
  Download copy(source.Id());
  const auto first = copy.Next().value();
  auto bytes = EncodeTransfer(kB, "till/1", source.Read(first).value());
  for (size_t n = 0; n < bytes.size(); ++n) {
    assert(!DecodeTransfer(kC, "till/1", 1, bytes.substr(0, n)));
  }
  assert(!DecodeTransfer(kC, "till/1", 1, bytes + "x"));
  assert(!DecodeTransfer(kC, "till/1", 0, bytes));
  assert(!DecodeTransfer(kC, "till/2", 1, bytes));
  assert(!DecodeTransfer(Options{"file", 2, kC.quorum}, "till/1", 1, bytes));
  assert(!DecodeTransfer(Options{"fees", 0, kC.quorum}, "till/1", 1, bytes));
  assert(!DecodeTransfer(Options{"fees", 2, {3, 3, 1}}, "till/1", 1, bytes));
  assert(!DecodeTransfer(kC, "till/1", 1, EncodeTransfer(kB, "till/1", Chunk{first, "Alic"})));

  bytes.back() ^= 1;
  auto damaged = DecodeTransfer(kC, "till/1", 1, bytes);
  assert(!copy.Receive(std::get<Chunk>(damaged.value())));
  assert(copy.Next() == first);
  assert(copy.Receive(RoundTrip(source, first)).value().state == "Alice");

  for (uint32_t offset : {1u, 5u, kChunkBytes, UINT32_MAX}) {
    assert(!source.Read({first.copy, offset}));
    auto wire = EncodeTransfer(kC, "till/1", first);
    for (int i = 0; i < 4; ++i) {
      wire[wire.size() - 1 - i] = static_cast<char>(offset >> (8 * i));
    }
    assert(!DecodeTransfer(kB, "till/1", 2, wire));
  }

  auto oversized = first;
  oversized.copy.size = kMaxStateBytes + 1;
  assert(!DecodeTransfer(kB, "till/1", 2, EncodeTransfer(kC, "till/1", oversized)));
  try {
    Download refused(oversized.copy);
    assert(false);
  } catch (const std::invalid_argument&) {
  }
}

void Size(size_t length) {
  const Checkpoint till{7, std::string(length, 'r')};
  const Pinned source(1, 3, 17, Frozen(till));
  Download copy(source.Id());
  size_t pages = 0;
  while (auto request = copy.Next()) {
    assert(request->offset == pages * kChunkBytes);
    const auto reply = RoundTrip(source, *request);
    const auto checkpoint = copy.Receive(reply);
    ++pages;
    if (checkpoint) {
      assert(checkpoint->cut == till.cut && checkpoint->state == till.state);
    }
  }
  assert(pages == (length == 0 ? 1 : (length + kChunkBytes - 1) / kChunkBytes));
}

}  // namespace
}  // namespace quorumkit::paxos

int main() {
  quorumkit::paxos::PromisedCopy();
  quorumkit::paxos::VotePages();
  quorumkit::paxos::LongestPolicy();
  quorumkit::paxos::LearnerRequests();
  quorumkit::paxos::ReplaceDuringTransfer();
  quorumkit::paxos::ChangeBallot();
  quorumkit::paxos::Damage();
  quorumkit::paxos::Size(0);
  quorumkit::paxos::Size(quorumkit::paxos::kChunkBytes);
  quorumkit::paxos::Size(quorumkit::paxos::kMaxStateBytes);
}
