#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <string>
#include <variant>
#include <vector>

namespace quorumkit::bpcon {

// Ada can take her receipt to any cashier. What else must the cashier
// know to check it? Start with the shop's trusted list of Ed25519 keys,
// in voter order. See Byzantizing Paxos by Refinement, section 6.1.
using PublicKey = std::array<uint8_t, 32>;

// One fixed group of 3f + 1 voters, at most 64. At most f can lie.
// Enroll a distinct valid key per voter. Honest voters save each vote
// before signing. Use positive configuration and slot numbers.
struct Drawing {
  std::string group;  // 1 to 255 bytes.
  uint64_t configuration;
  std::vector<PublicKey> voters;
  uint64_t slot;

  bool operator==(const Drawing&) const = default;
};

// Borrow the untrusted receipt bytes until Verify returns.
struct Certificate {
  std::span<const uint8_t> bytes;
};

enum class Rejection { kInvalidDrawing, kMalformed, kWrongStatement, kBadSigners, kBadSignature, kUnavailable };

// Keep the drawing with the answer. Only Verify can create a decision.
// A decision names the winner. Charging an account needs a separate
// receipt from the application.
class VerifiedDecision {
 public:
  [[nodiscard]] const Drawing& drawing() const { return drawing_; }
  [[nodiscard]] uint64_t round() const { return round_; }
  [[nodiscard]] const std::string& value() const { return value_; }

 private:
  friend std::variant<VerifiedDecision, Rejection> Verify(const Drawing&, Certificate);
  VerifiedDecision(const Drawing& drawing, uint64_t round, std::string value);

  // Moving a receipt must not leave another receipt with an empty name.
  const Drawing drawing_;
  const uint64_t round_;
  const std::string value_;
};

// Use the expected drawing from the shop's records. A successful check
// copies the drawing and the exact value, including any zero bytes.
[[nodiscard]] std::variant<VerifiedDecision, Rejection> Verify(const Drawing& expected, Certificate receipt);

}  // namespace quorumkit::bpcon
