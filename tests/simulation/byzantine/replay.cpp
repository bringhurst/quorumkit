#include <algorithm>
#include <array>
#include <cassert>
#include <cstdint>
#include <iostream>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "../../c/bpcon/pair.h"
#include "history.hpp"
#include "quorumkit/bpcon.h"

namespace caption {
namespace {

// Which check stops each conflicting decision in drawing.cpp? Give B a real
// test key. Try the same pages and votes on the C voters. Let a second
// observer predict both the saves and the bytes each voter can sign.
const Choice kSteve{1, "Steve"}, kAgain{2, "Steve"}, kShirley{2, "Shirley"};

const uint8_t* Bytes(std::string_view text) { return reinterpret_cast<const uint8_t*>(text.data()); }

std::string_view View(const uint8_t* bytes, size_t size) { return {reinterpret_cast<const char*>(bytes), size}; }

quorumkit_bpcon_proposal Proposal(const Choice& choice) {
  return {choice.round, Bytes(choice.name), choice.name.size()};
}

struct Keys {
  std::array<quorumkit_bpcon_key, 4> roster;
  std::vector<std::unique_ptr<TestSigner, decltype(&free_signer)>> keys;

  Keys() {
    for (Peer p : {A, B, C, D}) {
      keys.emplace_back(test_signer(p, roster[p].bytes), free_signer);
    }
  }

  std::string Public() const {
    std::string bytes;
    for (const auto& key : roster) {
      bytes += View(key.bytes, sizeof(key.bytes));
    }
    return bytes;
  }

  Signature Sign(Peer p, std::string_view text) const {
    Signature signature{p, {}};
    sign_pair(keys.at(p).get(), Bytes(text), text.size(), signature.bytes.data());
    return signature;
  }
};

class Registry {
 private:
  Keys keys_;
  quorumkit_bpcon_drawing drawing_{Bytes("book"), 4, 7, keys_.roster.data(), 4, 3};
  std::array<quorumkit_bpcon_image, 4> disks_{};
  History history_{keys_.Public()};

  quorumkit_bpcon_voter Reopen(Peer p) const { return {&drawing_, p, &disks_.at(p)}; }

  Signature Publish(Peer p, const Book& next, const std::string& expected, const quorumkit_bpcon_save& save) {
    assert(expected == View(save.text, save.size));
    auto& disk = disks_.at(p);
    disk = save.image;
    history_.Save(p, next, View(disk.bytes, disk.size), expected);

    const auto signature = keys_.Sign(p, View(save.text, save.size));
    assert(history_.Authentic(expected, signature));
    return signature;
  }

 public:
  Registry() {
    for (Peer p : {A, C, D}) {
      auto& disk = disks_.at(p);
      assert(quorumkit_bpcon_v2_create(&drawing_, p, &disk) == QUORUMKIT_BPCON_READY);
      assert(View(disk.bytes, disk.size) == history_.Disk(p, {}));
    }
  }

  const History& Observer() const { return history_; }
  quorumkit_bpcon_image Image(Peer p) const { return disks_.at(p); }

  Page Prepare(Peer p, uint64_t round) {
    auto next = history_.Last(p);
    assert(round > next.floor);
    next.floor = round;
    const auto text = history_.Report(p, next);
    quorumkit_bpcon_save save;
    assert(quorumkit_bpcon_v2_prepare(Reopen(p), round, &save) == QUORUMKIT_BPCON_READY);
    return {next, text, Publish(p, next, text, save)};
  }

  std::vector<Page> Blank() { return {Prepare(A, 1), Prepare(C, 1), Prepare(D, 1)}; }

  Page Story(Book book) const {
    const auto text = history_.Report(B, book);
    return {book, text, keys_.Sign(B, text)};
  }

  Signature Lie(uint8_t kind, const Choice& choice) const {
    return keys_.Sign(B, history_.Body(kind, choice) + Number(B, 1));
  }

  std::optional<Signature> Approve(Peer p, const Choice& choice, const std::vector<Page>& pages, uint64_t prior = 0) {
    auto next = history_.Last(p);
    const bool fresh = next.approvals.empty() || next.approvals.front().round < choice.round;
    const bool allowed = fresh && next.floor <= choice.round && history_.Allows(choice, prior, pages);

    std::vector<quorumkit_bpcon_report> reports;
    for (const auto& page : pages) {
      auto& report = reports.emplace_back();
      report.text = Bytes(page.text);
      report.size = page.text.size();
      std::ranges::copy(page.signature.bytes, report.signature);
    }

    quorumkit_bpcon_save save;
    const auto action =
        quorumkit_bpcon_v2_approve(Reopen(p), Proposal(choice), prior, reports.data(), reports.size(), &save);
    if (!allowed) {
      assert(action == QUORUMKIT_BPCON_INVALID_EVIDENCE || action == QUORUMKIT_BPCON_REFUSED);
      return std::nullopt;
    }

    assert(action == QUORUMKIT_BPCON_READY);
    next.floor = choice.round;
    std::erase_if(next.approvals, [&](const Choice& entry) { return entry.name == choice.name; });
    next.approvals.insert(next.approvals.begin(), choice);
    return Publish(p, next, history_.Body(kApproval, choice) + Number(p, 1), save);
  }

  // In the broken store only, give A its real image from before the
  // second prepare. Keep the observer's copy of the signed promise.
  std::optional<Signature> Vote(Peer p, const Choice& choice, const std::vector<Signature>& approvals,
                                const quorumkit_bpcon_image* old = nullptr) {
    auto next = history_.Last(p);
    auto voter = Reopen(p);
    if (old) {
      assert(p == A && next.floor == 2);
      voter.saved = old;
      next.floor = 1;
      assert(View(old->bytes, old->size) == history_.Disk(A, next));
    }
    const bool fresh = !next.vote || next.vote->round < choice.round;
    const bool allowed = fresh && next.floor <= choice.round && history_.Matches(kApproval, choice, approvals);

    std::vector<quorumkit_bpcon_approval> proof;
    for (const auto& signature : approvals) {
      auto& row = proof.emplace_back();
      row.peer = signature.signer;
      std::ranges::copy(signature.bytes, row.signature);
    }

    quorumkit_bpcon_save save;
    const auto action = quorumkit_bpcon_v2_cast(voter, Proposal(choice), proof.data(), proof.size(), &save);
    if (!allowed) {
      assert(action == QUORUMKIT_BPCON_INVALID_EVIDENCE || action == QUORUMKIT_BPCON_REFUSED);
      return std::nullopt;
    }

    assert(action == QUORUMKIT_BPCON_READY);
    next.floor = choice.round;
    next.vote = choice;
    return Publish(p, next, history_.Body(kVote, choice) + Number(p, 1), save);
  }

  bool Learn(const Choice& choice, const std::vector<Signature>& votes) const {
    const bool learned = history_.Learned(choice, votes);
    auto receipt = Number(votes.size(), 1) + history_.Body(kVote, choice);
    for (const auto& signature : votes) {
      receipt += Number(signature.signer, 1);
      receipt += View(signature.bytes.data(), signature.bytes.size());
    }

    quorumkit_bpcon_decision result;
    const auto checked = quorumkit_bpcon_v2_verify(&drawing_, {Bytes(receipt), receipt.size()}, &result);
    assert((checked == QUORUMKIT_BPCON_VERIFIED) == learned);
    if (learned) {
      assert(result.round == choice.round && View(result.value, result.size) == choice.name);
    }
    return learned;
  }
};

void RepeatedPage() {
  Registry registry;
  const auto blank = registry.Blank();
  const auto a = registry.Prepare(A, 2);
  const auto b = registry.Story({2, std::nullopt, {}});
  const auto c = registry.Approve(C, kSteve, blank).value();
  const auto d = registry.Approve(D, kSteve, blank).value();
  const std::vector approvals{registry.Lie(kApproval, kSteve), c, d};

  const auto before = registry.Observer();
  const auto voteC = registry.Vote(C, kSteve, approvals).value();
  const auto voteD = registry.Vote(D, kSteve, approvals).value();
  const std::vector votes{registry.Lie(kVote, kSteve), voteC, voteD};
  assert(registry.Learn(kSteve, votes));

  // Keep the real signatures. Try a history missing two saves, the
  // wrong message kind, a repeated signer and a changed signature.
  assert(!before.Matches(kVote, kSteve, votes));
  assert(!registry.Learn(kSteve, approvals));
  assert(!registry.Learn(kSteve, {votes.front(), voteC, voteC}));

  auto changed = votes;
  changed.back().bytes.back() ^= 1;
  assert(!registry.Learn(kSteve, changed));
  changed = votes;
  changed.front().bytes.front() ^= 1;
  assert(!registry.Learn(kSteve, changed));

  assert(!registry.Approve(A, kShirley, {a, b, b}));
  assert(!registry.Approve(C, kShirley, {a, b, b}));

  // B signs a second, contradictory page and stays home. Recover with
  // the real votes and two honest witnesses from C and D.
  const auto other = registry.Story({2, Choice{1, "Shirley"}, {{1, "Shirley"}}});
  const auto secondC = registry.Prepare(C, 2);
  const auto secondD = registry.Prepare(D, 2);
  assert(!registry.Approve(A, kShirley, {a, other, secondC, secondD}, 1));

  const std::vector pages{a, secondC, secondD};
  const std::vector next{registry.Approve(A, kAgain, pages, 1).value(), registry.Approve(C, kAgain, pages, 1).value(),
                         registry.Approve(D, kAgain, pages, 1).value()};
  assert(registry.Learn(kAgain, {registry.Vote(A, kAgain, next).value(), registry.Vote(C, kAgain, next).value(),
                                 registry.Vote(D, kAgain, next).value()}));
  assert(registry.Learn(kSteve, votes));
  assert(!registry.Observer().Regressed() && !registry.Observer().Conflict());
  std::cout << "Repeated B: rejected. Both receipts say Steve.\n";
}

void LostPromise(bool rollback) {
  Registry registry;
  const auto blank = registry.Blank();
  const auto old = registry.Image(A);
  const auto a = registry.Prepare(A, 2);
  const auto c = registry.Approve(C, kSteve, blank).value();
  const auto secondC = registry.Prepare(C, 2);
  const auto d = registry.Approve(D, kSteve, blank).value();
  const std::vector approvals{registry.Lie(kApproval, kSteve), c, d};

  const auto voteA = registry.Vote(A, kSteve, approvals, rollback ? &old : nullptr);
  assert(voteA.has_value() == rollback && registry.Observer().Regressed() == rollback);
  const auto voteD = registry.Vote(D, kSteve, approvals).value();
  std::vector steve{registry.Lie(kVote, kSteve), voteD};
  if (voteA) {
    steve.insert(steve.begin(), *voteA);
  }
  assert(registry.Learn(kSteve, steve) == rollback);

  const std::vector pages{a, registry.Story({2, std::nullopt, {}}), secondC};
  const std::vector next{registry.Approve(A, kShirley, pages).value(), registry.Lie(kApproval, kShirley),
                         registry.Approve(C, kShirley, pages).value()};

  const auto first = registry.Vote(A, kShirley, next).value();
  assert(!registry.Observer().Conflict());
  const auto second = registry.Vote(C, kShirley, next).value();
  assert(registry.Observer().Conflict() == rollback);
  assert(registry.Learn(kShirley, {first, registry.Lie(kVote, kShirley), second}));
  std::cout << (rollback ? "Old disk: Steve and Shirley.\n" : "Latest disk: only Shirley.\n");
}

}  // namespace
}  // namespace caption

int main() {
  caption::RepeatedPage();
  caption::LostPromise(false);
  caption::LostPromise(true);
}
