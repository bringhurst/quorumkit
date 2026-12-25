#include "quorumkit/bpcon/voter.hpp"

#include <algorithm>
#include <stdexcept>
#include <thread>
#include <utility>

#include "drawing.hpp"
#include "quorumkit/bpcon.h"

namespace quorumkit::bpcon::inline v2 {
namespace {

static_assert(Signature{}.size() == QUORUMKIT_BPCON_SIGNATURE_BYTES);

// A signature belongs to a seat. Take that number from the enrolled
// roster so the caller never has to match a key to a seat by hand.
uint8_t Seat(const Drawing& drawing, const PublicKey& key) {
  const auto& roster = drawing.voters;
  if (roster.size() > QUORUMKIT_BPCON_MAX_VOTERS) {
    throw std::invalid_argument("Too many BPCon voters");
  }

  const auto seat = std::ranges::find(roster, key);
  if (seat == roster.end()) {
    throw std::invalid_argument("Missing BPCon voter");
  }
  return static_cast<uint8_t>(seat - roster.begin());
}

quorumkit_bpcon_proposal Request(const Proposal& proposal) {
  return {proposal.round, reinterpret_cast<const uint8_t*>(proposal.value.data()), proposal.value.size()};
}

std::optional<Refusal> Rejected(quorumkit_bpcon_action action) {
  switch (action) {
    case QUORUMKIT_BPCON_READY:
      return std::nullopt;
    case QUORUMKIT_BPCON_INVALID_INPUT:
      return Refusal::kInvalidInput;
    case QUORUMKIT_BPCON_INVALID_EVIDENCE:
      return Refusal::kInvalidEvidence;
    case QUORUMKIT_BPCON_REFUSED:
      return Refusal::kNotAllowed;
    case QUORUMKIT_BPCON_INVALID_IMAGE:
      throw std::runtime_error("Invalid BPCon image");
    case QUORUMKIT_BPCON_VOTER_UNAVAILABLE:
      throw std::runtime_error("BPCon voter unavailable");
  }
  throw std::runtime_error("Unknown BPCon response");
}

}  // namespace

// What if A loses power inside Save? Leave the handle stopped until
// the host can prove which image survived. Even a throwing Save might
// have published the new promise. Never sign from the previous image.
class Voter::State {
 public:
  State(Drawing drawing, Identity& identity, Proposed proposed)
      : drawing(std::move(drawing)),
        native(this->drawing),
        peer(Seat(this->drawing, identity.key_)),
        identity(identity),
        proposed(std::move(proposed)) {
    if (!this->proposed) {
      throw std::invalid_argument("Missing BPCon proposal check");
    }
    if (identity.open_.test_and_set()) {
      throw std::logic_error("BPCon identity already open");
    }
  }

  ~State() { identity.open_.clear(); }

  void Create() {
    if (Rejected(quorumkit_bpcon_v2_create(&native.view, peer, &image))) {
      throw std::invalid_argument("Invalid BPCon drawing");
    }
    if (identity.Load()) {
      throw std::logic_error("BPCon voter already has an image");
    }

    identity.Save({image.bytes, image.size});
  }

  void Reopen() {
    const auto saved = identity.Load();
    if (!saved || saved->empty() || saved->size() > sizeof(image.bytes)) {
      throw std::runtime_error("Missing or damaged BPCon image");
    }

    image.size = saved->size();
    std::ranges::copy(*saved, image.bytes);
    ReadStatus();
  }

  quorumkit_bpcon_voter Local() const { return {&native.view, peer, &image}; }

  Status ReadStatus() const {
    quorumkit_bpcon_status status;
    if (Rejected(quorumkit_bpcon_v2_reopen(Local(), &status))) {
      throw std::invalid_argument("Invalid BPCon drawing");
    }
    return {status.floor, status.last_approval, status.last_vote, status.approval_count};
  }

  Signature Publish(const quorumkit_bpcon_save& save) {
    ready = false;
    identity.Save({save.image.bytes, save.image.size});
    image = save.image;

    const auto signature = identity.Sign({save.text, save.size});
    ready = true;
    return signature;
  }

  const Drawing drawing;
  const NativeDrawing native;
  const uint8_t peer;
  Identity& identity;
  const Proposed proposed;
  const std::thread::id owner = std::this_thread::get_id();
  bool ready = true;
  quorumkit_bpcon_image image{};
};

Voter::Voter(std::unique_ptr<State> state) : state_(std::move(state)) {}
Voter::~Voter() = default;
Voter::Voter(Voter&&) noexcept = default;

Voter Voter::Create(Drawing drawing, Identity& identity, Proposed proposed) {
  auto state = std::make_unique<State>(std::move(drawing), identity, std::move(proposed));
  state->Create();
  return Voter(std::move(state));
}

Voter Voter::Reopen(Drawing drawing, Identity& identity, Proposed proposed) {
  auto state = std::make_unique<State>(std::move(drawing), identity, std::move(proposed));
  state->Reopen();
  return Voter(std::move(state));
}

Voter::State& Voter::Current() const {
  if (!state_ || state_->owner != std::this_thread::get_id() || !state_->ready) {
    throw std::logic_error("BPCon voter stopped, busy or on another thread");
  }
  return *state_;
}

Status Voter::GetStatus() const { return Current().ReadStatus(); }

std::variant<Report, Refusal> Voter::Prepare(uint64_t round) {
  auto& state = Current();
  quorumkit_bpcon_save save{};
  if (auto error = Rejected(quorumkit_bpcon_v2_prepare(state.Local(), round, &save))) {
    return *error;
  }

  return Report{{save.text, save.text + save.size}, state.Publish(save)};
}

std::variant<Approval, Refusal> Voter::Approve(const Proposal& proposal, uint64_t prior,
                                               std::span<const Report> reports) {
  auto& state = Current();
  if (reports.size() > state.drawing.voters.size()) {
    return Refusal::kInvalidEvidence;
  }

  std::vector<quorumkit_bpcon_report> pages(reports.size());
  for (size_t i = 0; i < reports.size(); ++i) {
    const auto& page = reports[i];
    pages[i].text = page.text.data();
    pages[i].size = page.text.size();
    std::ranges::copy(page.signature, pages[i].signature);
  }

  quorumkit_bpcon_save save{};
  const auto action =
      quorumkit_bpcon_v2_approve(state.Local(), Request(proposal), prior, pages.data(), pages.size(), &save);
  if (auto error = Rejected(action)) {
    return *error;
  }

  // Blank reports can clear any name. The customers still have to
  // propose that name for this drawing before we can approve it.
  state.ready = false;
  const bool offered = state.proposed(state.drawing, proposal.value);
  state.ready = true;
  if (!offered) {
    return Refusal::kNotProposed;
  }

  return Approval{state.peer, state.Publish(save)};
}

std::variant<Vote, Refusal> Voter::Cast(const Proposal& proposal, std::span<const Approval> approvals) {
  auto& state = Current();
  if (approvals.size() > state.drawing.voters.size()) {
    return Refusal::kInvalidEvidence;
  }

  std::vector<quorumkit_bpcon_approval> proof(approvals.size());
  for (size_t i = 0; i < approvals.size(); ++i) {
    proof[i].peer = approvals[i].peer;
    std::ranges::copy(approvals[i].signature, proof[i].signature);
  }

  quorumkit_bpcon_save save{};
  const auto action = quorumkit_bpcon_v2_cast(state.Local(), Request(proposal), proof.data(), proof.size(), &save);
  if (auto error = Rejected(action)) {
    return *error;
  }

  return Vote{{save.text, save.text + save.size}, state.Publish(save)};
}

std::optional<std::vector<uint8_t>> Pack(std::span<const Vote> votes) {
  if (votes.empty() || votes.size() > QUORUMKIT_BPCON_MAX_VOTERS) {
    return std::nullopt;
  }

  const auto& first = votes.front().text;
  if (first.size() < 2 || first.size() > QUORUMKIT_BPCON_MAX_VOTE_TEXT) {
    return std::nullopt;
  }

  std::vector<uint8_t> bytes;
  bytes.reserve(first.size() + votes.size() * (1 + Signature{}.size()));
  bytes.push_back(static_cast<uint8_t>(votes.size()));
  bytes.insert(bytes.end(), first.begin(), first.end() - 1);

  for (const auto& vote : votes) {
    if (vote.text.size() != first.size() || !std::equal(first.begin(), first.end() - 1, vote.text.begin())) {
      return std::nullopt;
    }

    bytes.push_back(vote.text.back());
    bytes.insert(bytes.end(), vote.signature.begin(), vote.signature.end());
  }
  return bytes;
}

}  // namespace quorumkit::bpcon::inline v2
