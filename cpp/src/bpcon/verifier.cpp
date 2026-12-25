#include "quorumkit/bpcon/verifier.hpp"

#include <utility>

#include "drawing.hpp"
#include "quorumkit/bpcon.h"

namespace quorumkit::bpcon::inline v2 {

VerifiedDecision::VerifiedDecision(const Drawing& drawing, uint64_t round, std::string value)
    : drawing_(drawing), round_(round), value_(std::move(value)) {}

std::variant<VerifiedDecision, Rejection> Verify(const Drawing& expected, Certificate receipt) {
  const NativeDrawing drawing(expected);
  const quorumkit_bpcon_certificate certificate{receipt.bytes.data(), receipt.bytes.size()};
  quorumkit_bpcon_decision decision;
  switch (quorumkit_bpcon_v2_verify(&drawing.view, certificate, &decision)) {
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

}  // namespace quorumkit::bpcon::inline v2
