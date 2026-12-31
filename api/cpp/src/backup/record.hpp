// Which bytes did the worker send? The protocol checks its own published
// record before packing it. The archive layer owns part boundaries,
// protection and read-back. Only the protocol can interpret the result.
#pragma once

#include "archive.hpp"

namespace quorumkit::backup::detail {

// Both manifest and operator receipt pin the same protocol-specific fields.
std::string_view Protocol(const Cut& cut);
void WriteCut(raft::peer::Writer& out, const Cut& cut);
Cut ReadCut(raft::peer::Reader& in, std::string_view protocol);

Plan PrepareRecord(const std::filesystem::path& spool, Plan plan, std::string_view record, Budget budget,
                   Protection protection, Deadline deadline);

// Verify every protected part and the complete object before returning
// any bytes to a decoder. No application receipt is issued at this step.
std::string VerifyRecord(const Plan& plan, Protection protection, Destination& destination, Deadline deadline);

}  // namespace quorumkit::backup::detail
