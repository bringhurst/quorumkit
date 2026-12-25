#pragma once

#include "records.hpp"

namespace quorumkit::paxos::journal {

// B has a checkpoint at sequence seven. A promise takes sequence eight.
// A takeover can write every live vote together at nine. A new base
// at ten starts an empty segment. Reject any record from base seven.
struct Revision {
  uint64_t base;
  uint64_t sequence;
};

inline constexpr std::string_view kVersion = "PaxosBatch1";
inline constexpr size_t kHeader = 4 + kVersion.size() + 4 + kMaxGroupBytes + 4 * 8 + 4 + kMaxFormatBytes;
inline constexpr size_t kFrame = 4 + kHeader + kMaxFamilyOverhead + 8 + 8 + 4 + 8 + 8;
inline constexpr size_t kMaxBatchBytes = kFrame + kMaxSlots * (8 + 1 + 4 + kMaxCommandBytes);
inline constexpr size_t kMaxBatches = 65536;
inline constexpr size_t kMaxSegmentBytes = 128 * 1024 * 1024;
static_assert(kMaxBatchBytes <= kMaxSegmentBytes);

// A promise has no slots. A vote batch has one ballot and a consecutive
// range of slots. Read the new entries straight from the voter's table.
std::string EncodePromise(const Group& group, Revision revision, Ballot ballot);
std::string EncodeVotes(const Group& group, Revision revision, const Disk& disk, Slot first, Slot last);

// Pass exactly the published bytes. A bad batch invalidates the whole
// recovery. Only a successful return gives the caller a usable disk.
Generation Replay(const Group& group, Generation base, uint64_t sequence, std::string_view segment);

}  // namespace quorumkit::paxos::journal
