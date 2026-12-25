#include "quorumkit/bpcon/voter.hpp"

#include <algorithm>
#include <array>
#include <cassert>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <thread>
#include <type_traits>
#include <utility>

#include "../../c/bpcon/fixture.h"
#include "../../c/bpcon/keys.h"

namespace {

using quorumkit::bpcon::Approval;
using quorumkit::bpcon::Drawing;
using quorumkit::bpcon::Identity;
using quorumkit::bpcon::Pack;
using quorumkit::bpcon::Proposal;
using quorumkit::bpcon::PublicKey;
using quorumkit::bpcon::Refusal;
using quorumkit::bpcon::Rejection;
using quorumkit::bpcon::Report;
using quorumkit::bpcon::Signature;
using quorumkit::bpcon::VerifiedDecision;
using quorumkit::bpcon::Verify;
using quorumkit::bpcon::Vote;
using quorumkit::bpcon::Voter;

static_assert(!std::is_convertible_v<Approval, Vote>);
static_assert(!std::is_convertible_v<Vote, VerifiedDecision>);
static_assert(!std::is_copy_constructible_v<Voter>);

const Proposal kSteve{258, std::string("Steve\0", 6)};

bool Ordered(const Drawing& drawing, std::string_view value) {
  return drawing.group == "moon" && drawing.configuration == 7 && drawing.slot == 3 && value == kSteve.value;
}

template <typename Error>
void Fails(auto run) {
  try {
    run();
    assert(false);
  } catch (const Error&) {
  }
}

// Did A lose power before the save, after the save or after signing?
// Only the first cut lets A repeat that step after reopening the disk.
enum class Cut { kNone, kBeforeSave, kAfterSave, kBeforeSign, kAfterSign };
struct PowerLoss {};

class Notebook final : public Identity {
 public:
  explicit Notebook(uint8_t peer) : Notebook(peer, Key(peer)) {}

  const PublicKey key;
  Cut cut = Cut::kNone;
  bool fresh = true;
  std::optional<std::vector<uint8_t>> disk;
  std::string events;
  Voter* reenter = nullptr;

 private:
  using Signer = std::unique_ptr<EVP_PKEY, decltype(&EVP_PKEY_free)>;
  using KeyPair = std::pair<PublicKey, Signer>;

  static KeyPair Key(uint8_t peer) {
    quorumkit_bpcon_key key;
    auto* signer = voter(peer, &key);
    return {std::to_array(key.bytes), Signer(signer, EVP_PKEY_free)};
  }

  Notebook(uint8_t peer, KeyPair pair)
      : Identity(pair.first), key(pair.first), peer_(peer), signer_(std::move(pair.second)) {}

  std::optional<std::vector<uint8_t>> Load() override {
    if (!fresh) {
      throw std::runtime_error("Cannot rule out rollback");
    }
    return disk;
  }

  void Save(std::span<const uint8_t> image) override {
    if (reenter) {
      Fails<std::logic_error>([&] { (void)reenter->Prepare(1000); });
    }
    if (cut == Cut::kBeforeSave) {
      throw PowerLoss{};
    }

    assert(!image.empty() && image.front() == peer_);
    disk.emplace(image.begin(), image.end());
    events += 'S';
    if (cut == Cut::kAfterSave) {
      throw PowerLoss{};
    }
  }

  Signature Sign(std::span<const uint8_t> text) override {
    assert(disk && events.back() == 'S' && text.size() > 25 && text.back() == peer_);
    if (cut == Cut::kBeforeSign) {
      throw PowerLoss{};
    }

    Signature signature;
    sign_text(signer_.get(), text.data(), text.size(), signature.data());
    events += static_cast<char>('0' + text[24]);
    if (cut == Cut::kAfterSign) {
      throw PowerLoss{};
    }
    return signature;
  }

  const uint8_t peer_;
  Signer signer_;
};

struct Shop {
  Notebook a{0}, b{1}, c{2}, d{3};
  Drawing moon{"moon", 7, {a.key, b.key, c.key, d.key}, 3};
};

void Ownership() {
  Shop shop;
  auto& a = shop.a;
  Fails<std::runtime_error>([&] { Voter::Reopen(shop.moon, a, Ordered); });
  Fails<std::invalid_argument>([&] { Voter::Create(shop.moon, a, {}); });
  Notebook outsider(4);
  Fails<std::invalid_argument>([&] { Voter::Create(shop.moon, outsider, Ordered); });

  a.cut = Cut::kBeforeSave;
  Fails<PowerLoss>([&] { Voter::Create(shop.moon, a, Ordered); });
  assert(!a.disk);
  a.cut = Cut::kAfterSave;
  Fails<PowerLoss>([&] { Voter::Create(shop.moon, a, Ordered); });
  assert(a.disk && a.events == "S");

  a.cut = Cut::kNone;
  Fails<std::logic_error>([&] { Voter::Create(shop.moon, a, Ordered); });
  a.fresh = false;
  Fails<std::runtime_error>([&] { Voter::Reopen(shop.moon, a, Ordered); });
  a.fresh = true;

  auto mars = shop.moon;
  mars.group = "mars";
  Fails<std::runtime_error>([&] { Voter::Reopen(mars, a, Ordered); });
  {
    auto handle = Voter::Reopen(shop.moon, a, Ordered);
    Fails<std::logic_error>([&] { Voter::Reopen(shop.moon, a, Ordered); });
    std::thread([&] { Fails<std::logic_error>([&] { (void)handle.Prepare(1); }); }).join();

    auto live = std::move(handle);
    Fails<std::logic_error>([&] { (void)handle.GetStatus(); });
    a.reenter = &live;
    assert(std::holds_alternative<Report>(live.Prepare(258)));
    a.reenter = nullptr;
    assert(a.events == "SS3");
  }

  a.disk->pop_back();
  Fails<std::runtime_error>([&] { Voter::Reopen(shop.moon, a, Ordered); });
}

void InterruptedOrderCheck() {
  Notebook a(0);
  auto check =
      Voter::Create({"moon", 7, {a.key}, 3}, a, [](const Drawing&, std::string_view) -> bool { throw PowerLoss{}; });

  const std::array pages{std::get<Report>(check.Prepare(258))};
  Fails<PowerLoss>([&] { (void)check.Approve(kSteve, 0, pages); });
  Fails<std::logic_error>([&] { (void)check.Prepare(259); });
  assert(a.events == "SS3");
}

void Receipt() {
  Shop shop;
  auto a = Voter::Create(shop.moon, shop.a, Ordered);
  auto b = Voter::Create(shop.moon, shop.b, Ordered);
  auto c = Voter::Create(shop.moon, shop.c, Ordered);
  auto d = Voter::Create(shop.moon, shop.d, Ordered);

  assert(std::get<Refusal>(a.Prepare(0)) == Refusal::kInvalidInput);
  const std::array pages{std::get<Report>(a.Prepare(258)), std::get<Report>(c.Prepare(258)),
                         std::get<Report>(d.Prepare(258))};
  assert(std::get<Refusal>(a.Approve({258, "Steve"}, 0, pages)) == Refusal::kNotProposed);
  auto damaged = pages;
  damaged.back().signature.back() ^= 1;
  assert(std::get<Refusal>(a.Approve(kSteve, 0, damaged)) == Refusal::kInvalidEvidence);
  assert(shop.a.events == "SS3");

  const std::array approvals{std::get<Approval>(a.Approve(kSteve, 0, pages)),
                             std::get<Approval>(b.Approve(kSteve, 0, pages)),
                             std::get<Approval>(c.Approve(kSteve, 0, pages))};
  assert(std::get<Refusal>(d.Cast({258, "Steve"}, approvals)) == Refusal::kInvalidEvidence);
  std::array votes{std::get<Vote>(a.Cast(kSteve, approvals)), std::get<Vote>(b.Cast(kSteve, approvals)),
                   std::get<Vote>(d.Cast(kSteve, approvals))};
  assert(shop.a.events == "SS3S1S2" && shop.d.events == "SS3S2");

  const auto receipt = Pack(votes);
  assert(receipt && std::ranges::equal(*receipt, kReceipt));
  const auto winner = std::get<VerifiedDecision>(Verify(shop.moon, {*receipt}));
  assert(winner.value() == kSteve.value && winner.round() == 258);
  std::cout << "ABD: " << receipt->size() << " bytes match the Go receipt\n";

  votes.back() = votes[1];
  const auto repeated = Pack(votes);
  assert(repeated && std::get<Rejection>(Verify(shop.moon, {*repeated})) == Rejection::kBadSigners);
  votes.back().text[0] ^= 1;
  assert(!Pack(votes));
  votes.front().text.clear();
  assert(!Pack(votes) && !Pack({}));
}

// B, C and D can issue the instruction without A. Cut A's power on
// each of its three steps. Lose all replies and recover without B.
void PowerCut(int step, Cut cut) {
  Shop shop;
  auto b = Voter::Create(shop.moon, shop.b, Ordered);
  auto c = Voter::Create(shop.moon, shop.c, Ordered);
  auto d = Voter::Create(shop.moon, shop.d, Ordered);
  const std::array pages{std::get<Report>(b.Prepare(258)), std::get<Report>(c.Prepare(258)),
                         std::get<Report>(d.Prepare(258))};
  const std::array approvals{std::get<Approval>(b.Approve(kSteve, 0, pages)),
                             std::get<Approval>(c.Approve(kSteve, 0, pages)),
                             std::get<Approval>(d.Approve(kSteve, 0, pages))};
  (void)std::get<Vote>(c.Cast(kSteve, approvals));
  (void)std::get<Vote>(d.Cast(kSteve, approvals));

  {
    auto a = Voter::Create(shop.moon, shop.a, Ordered);
    Fails<PowerLoss>([&] {
      if (step == 1) {
        shop.a.cut = cut;
      }
      (void)std::get<Report>(a.Prepare(258));

      if (step == 2) {
        shop.a.cut = cut;
      }
      (void)std::get<Approval>(a.Approve(kSteve, 0, pages));

      if (step == 3) {
        shop.a.cut = cut;
      }
      (void)std::get<Vote>(a.Cast(kSteve, approvals));
    });
    Fails<std::logic_error>([&] { (void)a.Prepare(259); });
    Fails<std::logic_error>([&] { (void)a.GetStatus(); });
  }

  const int saved = step - (cut == Cut::kBeforeSave);
  const int signed_steps = step - (cut != Cut::kAfterSign);
  assert(shop.a.events == std::string("SS3S1S2").substr(0, 1 + saved + signed_steps));
  shop.a.cut = Cut::kNone;
  auto a = Voter::Reopen(shop.moon, shop.a, Ordered);
  const auto status = a.GetStatus();
  assert(status.floor == (saved >= 1 ? 258 : 0));
  assert(status.last_approval == (saved >= 2 ? 258 : 0) && status.approval_count == (saved >= 2 ? 1 : 0));
  assert(status.last_vote == (saved >= 3 ? 258 : 0));

  const std::array next{std::get<Report>(a.Prepare(259)), std::get<Report>(c.Prepare(259)),
                        std::get<Report>(d.Prepare(259))};
  assert(std::get<Refusal>(a.Cast(kSteve, approvals)) == Refusal::kNotAllowed);
  const Proposal again{259, kSteve.value};
  const std::array acd{std::get<Approval>(a.Approve(again, 258, next)), std::get<Approval>(c.Approve(again, 258, next)),
                       std::get<Approval>(d.Approve(again, 258, next))};
  const std::array votes{std::get<Vote>(a.Cast(again, acd)), std::get<Vote>(c.Cast(again, acd)),
                         std::get<Vote>(d.Cast(again, acd))};
  const auto receipt = Pack(votes);
  assert(receipt);
  const auto winner = std::get<VerifiedDecision>(Verify(shop.moon, {*receipt}));
  assert(winner.value() == kSteve.value && winner.round() == 259);
}

}  // namespace

int main() {
  Ownership();
  InterruptedOrderCheck();
  Receipt();

  for (int step = 1; step <= 3; ++step) {
    for (auto cut : {Cut::kBeforeSave, Cut::kAfterSave, Cut::kBeforeSign, Cut::kAfterSign}) {
      PowerCut(step, cut);
    }
  }
  std::cout << "ACD: Steve after all 12 power cuts\n";
}
