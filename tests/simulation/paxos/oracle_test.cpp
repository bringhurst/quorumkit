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
// Steve occupies slot one. An empty command occupies slot two.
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
  auto desk = Driver::Create(kOptions, saved);
  (void)desk.Prepare();
  (void)desk.Submit("Steve");
  (void)desk.Submit("");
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
  oracle.Offered("Alice");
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
      Reject("Wrong voting set", [&] { oracle.Received(changed, peer, To(reply, 0)); });
    }
  }

  const auto proposal = leader.Submit("Alice");
  Reject("Proposal before a prepare quorum", [&] { partial.Saved(a, *disk.image); });
  oracle.Saved(a, *disk.image);

  // A sees votes from B and C. No column has voted yet. Let D save
  // its vote and hide the reply from the observer until A announces Alice.
  for (Peer peer : {1, 2, 3}) {
    auto group = a;
    group.peer = peer;
    auto& book = books[peer];
    auto voter = Driver::Reopen(group, book);
    const auto vote = voter.Receive(0, To(proposal, peer));
    oracle.Saved(group, *book.image);
    oracle.Sent(group, vote.outgoing.at(0));

    const auto& bytes = To(vote, 0);
    const auto step = leader.Receive(peer, bytes);
    if (peer == 3) {
      assert(oracle.Choice(1).command == "Alice");
      Reject("Decision before enough replies", [&] { oracle.Sent(a, step.outgoing.at(0)); });
      oracle.Received(a, peer, bytes);
      oracle.Sent(a, step.outgoing.at(0));
      oracle.Delivered("g", step.ready.at(0), 0);
    } else {
      assert(step.outgoing.empty() && step.ready.empty());
      oracle.Received(a, peer, bytes);
      Reject("Application ran before a quorum saved the command", [&] { oracle.Delivered("g", {1, "Alice"}, 0); });
    }
  }
}

// The network may drop every packet. Check each one as it leaves the
// driver. Hide one save or delivery from the observer, then restore it.
void SendBeforeSaving() {
  const Options a{"file", 0, {4, 2, 3}};
  const Options b{"file", 1, a.quorum};
  const Options c{"file", 2, a.quorum};
  Notebook first, second, third;
  auto leader = Driver::Create(a, first);
  auto left = Driver::Create(b, second);
  auto right = Driver::Create(c, third);

  Oracle oracle;
  oracle.Saved(a, *first.image);
  oracle.Saved(b, *second.image);
  oracle.Saved(c, *third.image);

  auto missing = oracle;
  const auto prepare = leader.Prepare();
  const Packet request{1, To(prepare, 1)};
  Reject("Prepare before the owner's promise", [&] { oracle.Sent(a, request); });
  oracle.Saved(a, *first.image);
  oracle.Sent(a, request);
  Reject("Invalid Paxos destination", [&] { oracle.Sent(a, {4, request.bytes}); });
  Reject("Trailing data in Paxos packet", [&] { oracle.Sent(a, {1, request.bytes + 'x'}); });

  const auto promise = left.Receive(0, request.bytes);
  const auto& reply = promise.outgoing.at(0);
  Reject("Promise before the owner's save", [&] { missing.Saved(b, *second.image); });
  Reject("Promise without a save", [&] { oracle.Sent(b, reply); });
  oracle.Saved(b, *second.image);
  oracle.Sent(b, reply);
  Reject("Reply sent to the wrong owner", [&] { oracle.Sent(b, {2, reply.bytes}); });

  // A cannot count the promise until the reply arrives.
  assert(leader.Receive(1, reply.bytes).outgoing.empty());
  oracle.Offered("Steve");
  const auto submitted = leader.Submit("Steve");
  const Packet accept{1, To(submitted, 1)};
  auto lost = oracle;
  Reject("Proposal before a prepare quorum", [&] { lost.Saved(a, *first.image); });
  oracle.Received(a, 1, reply.bytes);
  Reject("Accept without the owner's vote", [&] { oracle.Sent(a, accept); });
  oracle.Saved(a, *first.image);
  oracle.Sent(a, accept);

  auto wrong = accept;
  wrong.bytes.back() = 'a';
  Reject("Accept without the owner's vote", [&] { oracle.Sent(a, wrong); });

  const auto vote = left.Receive(0, accept.bytes);
  const auto& answer = vote.outgoing.at(0);
  Reject("Reply without a saved vote", [&] { oracle.Sent(b, answer); });
  oracle.Saved(b, *second.image);
  oracle.Sent(b, answer);

  oracle.Sent(a, {2, To(submitted, 2)});
  const auto other = right.Receive(0, To(submitted, 2));
  oracle.Saved(c, *third.image);
  oracle.Sent(c, other.outgoing.at(0));
  assert(oracle.Choice(1).command == "Steve");

  // A, B and C have voted. A has heard twice from B. Only C's answer
  // can complete this quorum. Give the checker that answer last.
  for (int copy = 0; copy < 2; ++copy) {
    oracle.Received(a, 1, answer.bytes);
    assert(leader.Receive(1, answer.bytes).outgoing.empty());
  }

  const auto result = leader.Receive(2, To(other, 0));
  const Packet decision{1, To(result, 1)};
  Reject("Decision before enough replies", [&] { oracle.Sent(a, decision); });
  oracle.Received(a, 2, To(other, 0));
  oracle.Sent(a, decision);
  oracle.Delivered("file", result.ready.at(0), 0);

  wrong = decision;
  wrong.bytes.back() = 'a';
  Reject("Decision changed the proposal", [&] { oracle.Sent(a, wrong); });

  // The same command wins again in ballot five. Deliver C's old answer
  // after C has replaced its vote. Only the new answer counts here.
  const auto next = leader.Prepare();
  oracle.Saved(a, *first.image);
  const auto report = left.Receive(0, To(next, 1));
  oracle.Saved(b, *second.image);
  oracle.Sent(b, report.outgoing.at(0));
  oracle.Received(a, 1, To(report, 0));

  const auto recovered = leader.Receive(1, To(report, 0));
  oracle.Saved(a, *first.image);
  const auto fresh = left.Receive(0, To(recovered, 1));
  oracle.Saved(b, *second.image);
  oracle.Received(a, 1, To(fresh, 0));
  assert(leader.Receive(1, To(fresh, 0)).outgoing.empty());

  const auto last = right.Receive(0, To(recovered, 2));
  oracle.Saved(c, *third.image);
  oracle.Received(a, 2, To(other, 0));
  assert(leader.Receive(2, To(other, 0)).outgoing.empty());

  const auto repeated = leader.Receive(2, To(last, 0));
  const auto& announcement = repeated.outgoing.at(0);
  Reject("Decision before enough replies", [&] { oracle.Sent(a, announcement); });
  oracle.Received(a, 2, To(last, 0));
  oracle.Sent(a, announcement);
  assert(repeated.ready.empty());
}

void ReadTickets() {
  Notebook disk;
  auto desk = Driver::Create(kOptions, disk);
  Oracle oracle;
  oracle.Saved(kOptions, *disk.image);
  (void)desk.Prepare();
  oracle.Saved(kOptions, *disk.image);
  const auto marker = desk.BeginReadBarrier();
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

// B knows that Alice won. Withhold B's vote from the observer, then
// claim to have a checkpoint through slot one. Can the observer tell?
void CloseWithoutAChoice() {
  const Options a{"file", 0, {3, 2, 2}, "till/1"};
  const Options b{"file", 1, a.quorum, "till/1"};
  const Options c{"file", 2, a.quorum, "till/1"};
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

  oracle.Offered("Alice");
  const auto submitted = leader.Submit("Alice");
  oracle.Saved(a, *first.image);
  const auto receipt = voter.Receive(0, To(submitted, 1));
  (void)leader.Receive(1, To(receipt, 0));
  leader.SaveCheckpoint({1, "Alice"});
  Reject("Checkpoint skipped an unchosen slot", [&] { oracle.Saved(a, *first.image); });
  oracle.Saved(b, *second.image);
  oracle.Saved(a, *first.image);
  Reject("Disk skipped or repeated a generation", [&] { oracle.Saved(a, *first.image); });

  auto damaged = *first.image;
  damaged.base[damaged.base.find("Alice")] = 'E';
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
  // reuse slot one. Its first vote already breaks the cut rule.
  Notebook blank;
  auto forgetful = Driver::Create(a, blank);
  const auto empty = forgetful.Receive(2, To(takeover, 0));
  (void)next.Receive(0, To(empty, 2));
  oracle.Offered("Bob");
  assert(next.Submit("Bob").submitted == 1);
  Reject("Proposal before installing the greatest cut", [&] { oracle.Saved(c, *third.image); });
}

void ForgetAChoice() {
  std::vector<Journal::Contents> writes;
  Notebook disk;
  auto desk = Driver::Create(kOptions, disk);
  Oracle oracle;
  oracle.Saved(kOptions, *disk.image);

  disk.publish = [&](Journal::Update update) {
    disk.Commit(std::move(update));
    writes.push_back(*disk.image);
  };

  (void)desk.Prepare();
  const auto submitted = desk.Submit("Steve");
  (void)desk.Prepare();
  assert(writes.size() == 4);

  oracle.Offered("Steve");
  oracle.Offered("Frank");
  oracle.Saved(kOptions, writes[0]);
  Reject("Application ran before a quorum saved the command", [&] { oracle.Delivered("g", submitted.ready.at(0), 0); });
  oracle.Saved(kOptions, writes[1]);
  oracle.Delivered("g", submitted.ready.at(0), 0);
  auto wrong_ticket = submitted.ready.at(0);
  wrong_ticket.barrier = ReadBarrier{"g", 1, 1};
  Reject("Read finished on a command or hole", [&] { oracle.Delivered("g", wrong_ticket, 0); });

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
  quorumkit::paxos::test::SendBeforeSaving();
  quorumkit::paxos::test::ReadTickets();
  quorumkit::paxos::test::ForgetAChoice();
  quorumkit::paxos::test::CloseWithoutAChoice();
}
