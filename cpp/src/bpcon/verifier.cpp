#include "quorumkit/bpcon/verifier.hpp"

#include <algorithm>
#include <cstddef>
#include <utility>

#include "quorumkit/bpcon.h"

namespace quorumkit::bpcon {

VerifiedDecision::VerifiedDecision(const Drawing& drawing, uint64_t round, std::string value)
    : drawing_(drawing), round_(round), value_(std::move(value)) {}

std::variant<VerifiedDecision, Rejection> Verify(const Drawing& expected, Certificate receipt) {
  if (expected.voters.size() > QUORUMKIT_BPCON_MAX_VOTERS) {
    return Rejection::kInvalidDrawing;
  }

  quorumkit_bpcon_key keys[QUORUMKIT_BPCON_MAX_VOTERS];
  for (size_t i = 0; i < expected.voters.size(); ++i) {
    const auto& key = expected.voters[i];
    std::copy(key.begin(), key.end(), keys[i].bytes);
  }

  const auto* group = reinterpret_cast<const uint8_t*>(expected.group.data());
  const quorumkit_bpcon_drawing drawing{group, expected.group.size(),  expected.configuration,
                                        keys,  expected.voters.size(), expected.slot};
  const quorumkit_bpcon_certificate certificate{receipt.bytes.data(), receipt.bytes.size()};
  quorumkit_bpcon_decision decision;
  switch (quorumkit_bpcon_verify(&drawing, certificate, &decision)) {
    case QUORUMKIT_BPCON_VERIFIED:
      return VerifiedDecision(expected, decision.round, {reinterpret_cast<const char*>(decision.value), decision.size});
    case QUORUMKIT_BPCON_INVALID_DRAWING:
      return Rejection::kInvalidDrawing;
    case QUORUMKIT_BPCON_MALFORMED:
      return Rejection::kMalformed;
    case QUORUMKIT_BPCON_WRONG_STATEMENT:
      return Rejection::kWrongStatement;
    case QUORUMKIT_BPCON_BAD_SIGNERS:
      return Rejection::kBadSigners;
    case QUORUMKIT_BPCON_BAD_SIGNATURE:
      return Rejection::kBadSignature;
    case QUORUMKIT_BPCON_UNAVAILABLE:
      return Rejection::kUnavailable;
  }
  return Rejection::kUnavailable;
}

}  // namespace quorumkit::bpcon
