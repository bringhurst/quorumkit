#include <cstdint>
#include <cstring>
#include <span>
#include <string_view>
#include <variant>

#include "quorumkit/bpcon/verifier.hpp"
#include "record_io.hpp"

namespace quorumkit::bpcon::java {
namespace {

// Can a virtual thread check a receipt without owning a replica? Run
// the whole check in one call. The caller owns both buffers. No Lean
// object or native pointer crosses back into Java.
Drawing ReadDrawing(bytes::Reader& in) {
  Drawing drawing;
  drawing.group = in.Bytes(255);
  drawing.configuration = in.Number();
  drawing.slot = in.Number();

  const auto count = in.Byte();
  if (count > 64) {
    throw bytes::InvalidPacket();
  }

  drawing.voters.resize(count);
  for (auto& key : drawing.voters) {
    for (auto& byte : key) {
      byte = in.Byte();
    }
  }
  return drawing;
}

uint8_t Reason(Rejection error) {
  switch (error) {
    case Rejection::kInvalidDrawing:
      return 1;
    case Rejection::kMalformed:
      return 2;
    case Rejection::kWrongStatement:
      return 3;
    case Rejection::kBadSigners:
      return 4;
    case Rejection::kBadSignature:
      return 5;
    case Rejection::kUnavailable:
      return 6;
  }
  return 6;
}

}  // namespace

extern "C" [[gnu::visibility("default")]] int32_t qk_java_bpcon_verify(const char* input, int64_t size, char* output,
                                                                       int64_t capacity) noexcept {
  try {
    if (!input || size < 0 || !output || capacity < 1) {
      return 0;
    }

    bytes::Reader in{std::string_view(input, static_cast<size_t>(size))};
    const auto drawing = ReadDrawing(in);
    const std::span receipt(reinterpret_cast<const uint8_t*>(in.data.data()), in.data.size());
    const auto answer = Verify(drawing, {receipt});
    if (const auto* error = std::get_if<Rejection>(&answer)) {
      output[0] = static_cast<char>(Reason(*error));
      return 1;
    }

    const auto& decision = std::get<VerifiedDecision>(answer);
    bytes::Writer result;
    result.Byte(0);
    result.Long(decision.round());
    result.data.append(decision.value());
    if (result.data.size() > static_cast<size_t>(capacity)) {
      return 0;
    }

    std::memcpy(output, result.data.data(), result.data.size());
    return static_cast<int32_t>(result.data.size());
  } catch (...) {
    return 0;
  }
}

}  // namespace quorumkit::bpcon::java
