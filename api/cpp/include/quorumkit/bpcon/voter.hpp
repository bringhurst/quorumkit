#pragma once

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <variant>
#include <vector>

#include "quorumkit/bpcon/verifier.hpp"

namespace quorumkit::bpcon::inline v2 {

// Can D vote for Steve after approving Shirley? Pass D the approvals
// from A, B and C. Check what D remembers after a restart. See Lamport,
// Byzantizing Paxos by Refinement, sections 5 and 6.1.
using Signature = std::array<uint8_t, 64 + 3309>;

struct Proposal {
  uint64_t round;
  std::string value;  // Up to 1,024 bytes.
};

// Reports (1b) and votes (2b) own the signed text, including the voter
// number. Rebuild an approval (2av) from the drawing and proposal.
struct Report {
  std::vector<uint8_t> text;
  Signature signature;
};

struct Approval {
  uint8_t peer;
  Signature signature;
};

struct Vote {
  std::vector<uint8_t> text;
  Signature signature;
};

// Pack a common body and the signatures in the order given. A missing
// or mismatched body gives no receipt. Pass the bytes to Verify to check
// the drawing, signer order, quorum and signatures.
[[nodiscard]] std::optional<std::vector<uint8_t>> Pack(std::span<const Vote> votes);

// One writer owns the disk and both signing keys for this voter and drawing.
// Enforce that rule across processes and protect the disk from rollback.
// Throw on any failure, including doubt about the latest image. Only a
// new identity may start with no image. Never recreate a lost voter.
class Identity {
 public:
  virtual ~Identity() = default;

 protected:
  explicit Identity(PublicKey key) : key_(key) {}

  virtual std::optional<std::vector<uint8_t>> Load() = 0;
  // Atomically replace the image and wait for stable storage.
  virtual void Save(std::span<const uint8_t> image) = 0;

  // Sign the same text twice. Return Ed25519 followed by pure ML-DSA-65
  // with an empty context. Throw if either signature fails.
  virtual Signature Sign(std::span<const uint8_t> text) = 0;

 private:
  friend class Voter;
  const PublicKey key_;
  std::atomic_flag open_ = ATOMIC_FLAG_INIT;
};

// Check the exact name against authenticated customer orders for this
// drawing. Admit at most 16 distinct names across all ballots.
using Proposed = std::function<bool(const Drawing&, std::string_view)>;

enum class Refusal { kInvalidInput, kInvalidEvidence, kNotProposed, kNotAllowed };

// Zero marks an empty column.
struct Status {
  uint64_t floor;
  uint64_t last_approval;
  uint64_t last_vote;
  size_t approval_count;
};

// Serialize calls on one thread. Keep the identity alive until close.
// All spans are borrowed for one call. Keep inputs unchanged throughout.
// Never reenter from a callback. A callback failure stops this voter.
// Reopen from the latest disk and use a higher ballot after a lost reply.
class Voter {
 public:
  static Voter Create(Drawing drawing, Identity& identity, Proposed proposed);
  static Voter Reopen(Drawing drawing, Identity& identity, Proposed proposed);
  ~Voter();

  Voter(const Voter&) = delete;
  Voter& operator=(const Voter&) = delete;
  Voter(Voter&&) noexcept;

  [[nodiscard]] std::variant<Report, Refusal> Prepare(uint64_t round);

  // Cite zero for blank votes (BP3a) or an earlier ballot for BP3c.
  [[nodiscard]] std::variant<Approval, Refusal> Approve(const Proposal& proposal, uint64_t prior,
                                                        std::span<const Report> reports);

  // Present matching approvals in increasing voter order.
  [[nodiscard]] std::variant<Vote, Refusal> Cast(const Proposal& proposal, std::span<const Approval> approvals);
  [[nodiscard]] Status GetStatus() const;

 private:
  class State;
  explicit Voter(std::unique_ptr<State> state);
  State& Current() const;
  std::unique_ptr<State> state_;
};

}  // namespace quorumkit::bpcon::inline v2
