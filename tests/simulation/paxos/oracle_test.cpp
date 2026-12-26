#include "oracle.hpp"

#include <array>
#include <cassert>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "../../cpp/paxos/notebook.hpp"

namespace quorumkit::paxos::test {
namespace {

// Can the driver and the checker make the same mistake? Spell out the
// record for peer zero of group g. Both votes belong to ballot one.
// Steve occupies slot one. An empty order occupies slot two.
constexpr char kImage[] =
    "\0\0\0\012PaxosDisk2"
    "\0\0\0\1g"
    "\0\0\0\0\0\0\0\1"  // Size, prepare and accept counts.
    "\0\0\0\0\0\0\0\1"
    "\0\0\0\0\0\0\0\1"
    "\0\0\0\0\0\0\0\0"  // Peer.
    "\0\0\0\0"          // Full log.
    "\0\0\0\0\0\0\0\4"  // Base sequence.
    "\0\0\0\0\0\0\0\1"  // Promise.
    "\0\0\0\0\0\0\0\0"  // Cut and empty state.
    "\0\0\0\0"
    "\0\0\0\2"
    "\0\0\0\0\0\0\0\1"
    "\0\0\0\0\0\0\0\1"
    "\1\0\0\0\5Steve"
    "\0\0\0\0\0\0\0\2"
    "\0\0\0\0\0\0\0\1"
    "\1\0\0\0\0"
    "\0\0\0\x86\0\0\0\0\x5e\x69\x06\xde";

const Options kOptions{"g", 0, {1, 1, 1}};

template <class Action>
void Reject(std::string_view problem, Action action) {
  try {
    action();
    assert(false);
  } catch (const std::runtime_error& error) {
    assert(error.what() == problem);
  }
}

void GoldenImage() {
  const std::string golden(kImage, sizeof(kImage) - 1);
  const auto disk = Reference::Base(kOptions, golden);
  assert(disk.promised == 1 && disk.accepted.size() == 2);
  assert(disk.accepted.at(1).value.command == "Steve");
  assert(disk.accepted.at(2).value.command == "");

  Notebook saved;
  auto shop = Driver::Create(kOptions, saved);
  (void)shop.Prepare();
  (void)shop.Submit("Steve");
  (void)shop.Submit("");
  const auto replayed = Reference::Recover(kOptions, *saved.image);
  assert(replayed.generation == disk.generation && replayed.promised == disk.promised);
  assert(replayed.accepted == disk.accepted);

  // Replace the final command flag and omit the length. This is a hole.
  const auto skip = golden.substr(0, golden.size() - 17) + std::string("\0\0\0\0\x82\0\0\0\0\x45\0\6\xd9", 13);
  assert(!Reference::Base(kOptions, skip).accepted.at(2).value.command);
  Notebook with_hole;
  with_hole.Seed(4, skip);
  auto recovered = Driver::Reopen(kOptions, with_hole);
  const auto step = recovered.Prepare();
  assert(step.ready.size() == 2 && !step.ready.at(1).command);
  Reject("Wrong generation length", [&] { Reference::Base(kOptions, skip.substr(0, skip.size() - 1)); });
  Reject("Wrong generation length", [&] { Reference::Base(kOptions, golden + '\0'); });
}

// A has promises from ABD. Then ABC vote. A count of three would
// open the ballot too soon and print a receipt before any column voted.
void CountTheWrongPeers() {
  constexpr char kGrid[] =
      "\0\0\0\015SetPaxosDisk2"
      "\0\0\0\1g"
      "\0\0\0\0\0\0\0\6"
      "\0\0\0\2"
      "\0\0\0\0\0\0\0\7"    // ABC
      "\0\0\0\0\0\0\0\070"  // DEF
      "\0\0\0\3"
      "\0\0\0\0\0\0\0\011"  // AD
      "\0\0\0\0\0\0\0\022"  // BE
      "\0\0\0\0\0\0\0\044"  // CF
      "\0\0\0\0\0\0\0\0"    // A
      "\0\0\0\0"            // Full log.
      "\0\0\0\0\0\0\0\1"    // Base sequence.
      "\0\0\0\0\0\0\0\0"    // No promise yet.
      "\0\0\0\0\0\0\0\0"    // No cut.
      "\0\0\0\0\0\0\0\0"    // No state or votes.
      "\0\0\0\x7a\0\0\0\0\x95\x80\6\x6e";
  const FamilyOptions a{"g", 0, 6, {7, 56}, {9, 18, 36}};
  Notebook disk;
  auto leader = Driver::Create(a, disk);
  assert(disk.image->base == std::string(kGrid, sizeof(kGrid) - 1));

  auto changed = a;
  changed.accepts = {10, 17, 36};
  Reject("Wrong voting set", [&] { Reference::Recover(changed, *disk.image); });
  auto fewer = a;
  fewer.prepares.pop_back();
  Reject("Wrong number of voting sets", [&] { Reference::Recover(fewer, *disk.image); });

  Oracle oracle;
  oracle.Offered("Ada");
  oracle.Saved(a, *disk.image);
  const auto prepare = leader.Prepare();
  oracle.Saved(a, *disk.image);

  // Let C's promise reach the real owner. Hide it from one observer.
  std::array<Notebook, 4> books;
  auto partial = oracle;
  for (Peer peer : {1, 3, 2}) {
    auto group = a;
    group.peer = peer;
    auto& book = books[peer];
    auto voter = Driver::Create(group, book);
    oracle.Saved(group, *book.image);
    const auto reply = voter.Receive(0, To(prepare, peer));
    oracle.Saved(group, *book.image);
    oracle.Received(a, peer, To(reply, 0));
    (void)leader.Receive(peer, To(reply, 0));

    if (peer == 3) {
      partial = oracle;
      partial.Received(a, peer, To(reply, 0));
      Reject("Wrong voting set", [&] { Reference::Promise(changed, peer, To(reply, 0)); });
    }
  }

  const auto order = leader.Submit("Ada");
  Reject("Proposal before a prepare quorum", [&] { partial.Saved(a, *disk.image); });
  oracle.Saved(a, *disk.image);

  for (Peer peer : {1, 2, 3}) {
    auto group = a;
    group.peer = peer;
    auto& book = books[peer];
    auto voter = Driver::Reopen(group, book);
    (void)voter.Receive(0, To(order, peer));
    oracle.Saved(group, *book.image);
    if (peer == 2) {
      Reject("Application ran before a quorum saved the command", [&] { oracle.Delivered("g", {1, "Ada"}, 0); });
    }
  }

  // A and D saved the order. Drop every acknowledgment.
  assert(oracle.Choice(1).command == "Ada");
}

void ReadTickets() {
  Notebook disk;
  auto shop = Driver::Create(kOptions, disk);
  Oracle oracle;
  oracle.Saved(kOptions, *disk.image);
  (void)shop.Prepare();
  oracle.Saved(kOptions, *disk.image);
  const auto marker = shop.BeginReadBarrier();
  Reject("Marker without a read", [&] { oracle.Saved(kOptions, disk.image.value()); });

  const auto ticket = oracle.Read(kOptions);
  assert(marker.started_read == ticket);
  Reject("Read ticket reused", [&] { (void)oracle.Read(kOptions); });
  const std::string tag("\2\0\0\0\0\0\0\0\1", 9);
  const auto& segment = disk.image->segment;
  assert(segment.substr(segment.size() - 8 - tag.size(), tag.size()) == tag);
  oracle.Saved(kOptions, disk.image.value());

  auto delivered = marker.ready.at(0);
  oracle.Delivered("g", delivered, 0);
  Reject("Wrong ticket finished a read", [&] { oracle.Delivered("other", delivered, 0); });
  delivered.barrier.reset();
  Reject("Wrong ticket finished a read", [&] { oracle.Delivered("g", delivered, 0); });
}

// B knows that Ada won. Withhold B's vote from the observer, then
// claim to have a checkpoint through slot one. Can the observer tell?
void CloseWithoutAChoice() {
  const Options a{"moon", 0, {3, 2, 2}, "till/1"};
  const Options b{"moon", 1, a.quorum, "till/1"};
  const Options c{"moon", 2, a.quorum, "till/1"};
  Oracle oracle;
  Notebook first, second, third;
  auto leader = Driver::Create(a, first);
  auto voter = Driver::Create(b, second);
  auto next = Driver::Create(c, third);
  oracle.Saved(a, *first.image);
  oracle.Saved(b, *second.image);
  oracle.Saved(c, *third.image);

  const auto prepare = leader.Prepare();
  oracle.Saved(a, *first.image);
  const auto reply = voter.Receive(0, To(prepare, 1));
  oracle.Saved(b, *second.image);
  oracle.Received(a, 1, To(reply, 0));
  (void)leader.Receive(1, To(reply, 0));

  oracle.Offered("Ada");
  const auto sale = leader.Submit("Ada");
  oracle.Saved(a, *first.image);
  const auto receipt = voter.Receive(0, To(sale, 1));
  (void)leader.Receive(1, To(receipt, 0));
  leader.SaveCheckpoint({1, "Ada"});
  Reject("Checkpoint skipped an unchosen slot", [&] { oracle.Saved(a, *first.image); });
  oracle.Saved(b, *second.image);
  oracle.Saved(a, *first.image);
  Reject("Disk skipped or repeated a generation", [&] { oracle.Saved(a, *first.image); });

  auto damaged = *first.image;
  damaged.base[damaged.base.find("Ada")] = 'E';
  Reject("Wrong generation checksum", [&] { Reference::Recover(a, damaged); });
  const auto takeover = next.Prepare();
  oracle.Saved(c, *third.image);
  const auto offer = leader.Receive(2, To(takeover, 0));
  oracle.Saved(a, *first.image);
  auto wrong = To(offer, 2);
  wrong[wrong.size() - 5] ^= 1;  // Last checksum byte before the empty vote count.
  Reject("Promise names the wrong checkpoint", [&] { oracle.Received(c, 0, wrong); });
  oracle.Received(c, 0, To(offer, 2));

  // Show C an empty promise in place of the genuine one. C tries to
  // sell the same drawing. Its first vote already breaks the cut rule.
  Notebook blank;
  auto forgetful = Driver::Create(a, blank);
  const auto empty = forgetful.Receive(2, To(takeover, 0));
  (void)next.Receive(0, To(empty, 2));
  oracle.Offered("Bo");
  assert(next.Submit("Bo").submitted == 1);
  Reject("Proposal before installing the greatest cut", [&] { oracle.Saved(c, *third.image); });
}

void ForgetAChoice() {
  std::vector<Journal::Contents> writes;
  Notebook disk;
  auto shop = Driver::Create(kOptions, disk);
  Oracle oracle;
  oracle.Saved(kOptions, *disk.image);

  disk.publish = [&](Journal::Update update) {
    disk.Commit(std::move(update));
    writes.push_back(*disk.image);
  };

  (void)shop.Prepare();
  const auto sale = shop.Submit("Steve");
  (void)shop.Prepare();
  assert(writes.size() == 4);

  oracle.Offered("Steve");
  oracle.Offered("Frank");
  oracle.Saved(kOptions, writes[0]);
  Reject("Application ran before a quorum saved the command", [&] { oracle.Delivered("g", sale.ready.at(0), 0); });
  oracle.Saved(kOptions, writes[1]);
  oracle.Delivered("g", sale.ready.at(0), 0);
  auto wrong_ticket = sale.ready.at(0);
  wrong_ticket.barrier = ReadBarrier{"g", 1, 1};
  Reject("Read finished on an order or hole", [&] { oracle.Delivered("g", wrong_ticket, 0); });

  auto missing = Reference::Recover(kOptions, writes[2]);
  missing.accepted.clear();
  Reject("Disk forgot a slot", [&] { oracle.Observe(kOptions, missing); });
  oracle.Saved(kOptions, writes[2]);

  auto wrong = Reference::Recover(kOptions, writes[3]);
  wrong.accepted.at(1).value.command = "Frank";
  Reject("Proposal ignored the highest reported vote", [&] { oracle.Observe(kOptions, wrong); });
  oracle.Saved(kOptions, writes[3]);
  assert(oracle.LastChoice() == 1);
}

}  // namespace
}  // namespace quorumkit::paxos::test

int main() {
  quorumkit::paxos::test::GoldenImage();
  quorumkit::paxos::test::CountTheWrongPeers();
  quorumkit::paxos::test::ReadTickets();
  quorumkit::paxos::test::ForgetAChoice();
  quorumkit::paxos::test::CloseWithoutAChoice();
}
