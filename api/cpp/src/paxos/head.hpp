#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>

#include "adler32.hpp"
#include "quorumkit/paxos/journal.hpp"
#include "record_io.hpp"

namespace quorumkit::paxos::journal {

// Which prefix of which segment belongs to B? One record names the
// file pair and covers every byte the reader will need on restart.
inline constexpr std::string_view kHeadVersion = "PaxosHead1";
inline constexpr size_t kHeadSize = 4 + kHeadVersion.size() + 1 + 3 * 8 + 4 + 3 * 8;

struct Head {
  Journal::Cursor cursor;
  uint8_t side;
  size_t base_size;
  uint32_t base_sum;
  uint32_t segment_sum;

  std::string Encode() const {
    bytes::Writer out;
    out.Bytes(kHeadVersion);
    out.Byte(side);
    out.Long(cursor.base);
    out.Long(cursor.sequence);
    out.Long(cursor.bytes);
    out.Count(base_size);
    out.Long(base_sum);
    out.Long(segment_sum);
    out.Long(bytes::Adler32(out.data));
    return std::move(out.data);
  }
};

}  // namespace quorumkit::paxos::journal
