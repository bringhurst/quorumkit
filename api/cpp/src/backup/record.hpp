// Which bytes did the worker send? The protocol checks its own published
// record before packing it. The archive layer owns part boundaries,
// protection and read-back. Only the protocol can interpret the result.
#pragma once

#include "archive.hpp"

namespace quorumkit::backup::detail {

// Both manifest and operator receipt pin the same protocol-specific fields.
void WriteDigest(bytes::Writer& out, const Digest& value);
Digest ReadDigest(bytes::Reader& in);
std::string_view Protocol(const Cut& cut);
void WriteCut(raft::peer::Writer& out, const Cut& cut);
Cut ReadCut(raft::peer::Reader& in, std::string_view protocol);

// A reviewed deletion uses the same exact keys and protected lengths
// as the uploader. A part number starts at zero.
uint32_t PartCount(const Plan& plan);
uint64_t ProtectedBytes(const Plan& plan, uint32_t part);

// Read exactly one range. The borrow lasts until the next call. A file
// reader checks the entire stream against the digest from its ready marker.
struct Stream {
  std::function<std::string_view(uint64_t offset, size_t length)> read;
  std::optional<Digest> expected;
};

Plan PrepareStream(const std::filesystem::path& spool, Plan plan, const Stream& stream, Budget budget,
                   Protection protection, Deadline deadline);

Plan PrepareRecord(const std::filesystem::path& spool, Plan plan, std::string_view record, Budget budget,
                   Protection protection, Deadline deadline);

// Write only into a private candidate. Each block passed its own check.
// The final digest and deadline must also pass before any application load.
Digest VerifyStream(const Plan& plan, Protection protection, Destination& destination, Deadline deadline,
                    const Sink& stage);

// Verify every protected part and the complete object before returning
// any bytes to a decoder. No application receipt is issued at this step.
std::string VerifyRecord(const Plan& plan, Protection protection, Destination& destination, Deadline deadline);

}  // namespace quorumkit::backup::detail
