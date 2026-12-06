#include "quorumkit/braft/log_record.hpp"

#include <array>
#include <bit>
#include <limits>
#include <utility>

#include "record_format.hpp"

namespace quorumkit::braft {
namespace {

constexpr std::size_t kMaxPayloadSize = std::numeric_limits<int32_t>::max();

uint32_t Byte(char value) { return static_cast<unsigned char>(value); }

template <typename UInt>
UInt ReadNetworkOrder(std::string_view bytes) {
  UInt value = 0;
  for (char byte : bytes) {
    value = (value << 8) | Byte(byte);
  }

  return value;
}

template <typename UInt>
void WriteNetworkOrder(UInt value, char* bytes) {
  for (std::size_t i = sizeof(value); i > 0; --i) {
    bytes[i - 1] = static_cast<char>(value & 0xff);
    value >>= 8;
  }
}

constexpr std::array<uint32_t, 256> CrcTable() {
  std::array<uint32_t, 256> table{};
  for (uint32_t i = 0; i < table.size(); ++i) {
    uint32_t crc = i;
    for (int bit = 0; bit < 8; ++bit) {
      crc = (crc >> 1) ^ ((crc & 1) ? 0x82f63b78 : 0);
    }

    table[i] = crc;
  }

  return table;
}

uint32_t Crc32c(std::string_view bytes) {
  static constexpr auto table = CrcTable();
  uint32_t crc = ~uint32_t{0};
  for (char byte : bytes) {
    crc = table[(crc ^ Byte(byte)) & 0xff] ^ (crc >> 8);
  }

  return ~crc;
}

uint32_t MurmurBlock(uint32_t block) { return std::rotl(block * 0xcc9e2d51u, 15) * 0x1b873593u; }

// MurmurHash3 x86_32 with seed zero, as used by braft.
uint32_t Murmur3(std::string_view bytes) {
  uint32_t hash = 0;
  const auto length = static_cast<uint32_t>(bytes.size());
  while (bytes.size() >= 4) {
    const uint32_t block = Byte(bytes[0]) | (Byte(bytes[1]) << 8) | (Byte(bytes[2]) << 16) | (Byte(bytes[3]) << 24);
    hash = std::rotl(hash ^ MurmurBlock(block), 13) * 5 + 0xe6546b64u;
    bytes.remove_prefix(4);
  }

  uint32_t tail = 0;
  for (std::size_t i = 0; i < bytes.size(); ++i) {
    tail |= Byte(bytes[i]) << (8 * i);
  }

  hash ^= MurmurBlock(tail) ^ length;
  hash = (hash ^ (hash >> 16)) * 0x85ebca6bu;
  hash = (hash ^ (hash >> 13)) * 0xc2b2ae35u;
  return hash ^ (hash >> 16);
}

bool ValidType(EntryType type, std::size_t size) {
  switch (type) {
    case EntryType::kNoOp:
      return size == 0;
    case EntryType::kData:
    case EntryType::kConfiguration:
      return true;
  }

  return false;
}

bool ValidChecksum(Checksum checksum) { return checksum == Checksum::kMurmur3 || checksum == Checksum::kCrc32c; }

uint32_t Sum(Checksum checksum, std::string_view bytes) {
  return checksum == Checksum::kCrc32c ? Crc32c(bytes) : Murmur3(bytes);
}

}  // namespace

std::error_code detail::DecodeRecordHeader(std::string_view bytes, RecordHeader& header) {
  if (bytes.size() < kRecordHeaderSize) {
    return std::make_error_code(std::errc::no_message);
  }

  const auto term = ReadNetworkOrder<uint64_t>(bytes.substr(0, 8));
  const auto type = static_cast<EntryType>(Byte(bytes[8]));
  const auto checksum = static_cast<Checksum>(Byte(bytes[9]));
  const auto size = ReadNetworkOrder<uint32_t>(bytes.substr(12, 4));
  const auto data_sum = ReadNetworkOrder<uint32_t>(bytes.substr(16, 4));
  const auto header_sum = ReadNetworkOrder<uint32_t>(bytes.substr(20, 4));
  if (term == 0 || term > static_cast<uint64_t>(std::numeric_limits<int64_t>::max()) || size > kMaxPayloadSize ||
      bytes[10] != 0 || bytes[11] != 0 || !ValidType(type, size) || !ValidChecksum(checksum) ||
      Sum(checksum, bytes.substr(0, 20)) != header_sum) {
    return std::make_error_code(std::errc::illegal_byte_sequence);
  }

  header = {.term = static_cast<int64_t>(term),
            .type = type,
            .checksum = checksum,
            .length = size,
            .data_checksum = data_sum};
  return {};
}

bool detail::PayloadMatches(const RecordHeader& header, std::string_view payload) {
  return payload.size() == header.length && Sum(header.checksum, payload) == header.data_checksum;
}

bool detail::ValidLogRecord(LogRecord record, Checksum checksum) {
  return record.term > 0 && record.payload.size() <= kMaxPayloadSize && ValidType(record.type, record.payload.size()) &&
         ValidChecksum(checksum);
}

std::error_code DecodeLogRecord(std::string_view bytes, LogRecord& record, std::size_t& consumed) {
  detail::RecordHeader header;
  if (auto ec = detail::DecodeRecordHeader(bytes, header)) {
    return ec;
  }

  if (bytes.size() - detail::kRecordHeaderSize < header.length) {
    return std::make_error_code(std::errc::no_message);
  }

  const auto payload = bytes.substr(detail::kRecordHeaderSize, header.length);
  if (!detail::PayloadMatches(header, payload)) {
    return std::make_error_code(std::errc::illegal_byte_sequence);
  }

  record = {.term = header.term, .type = header.type, .payload = payload};
  consumed = detail::kRecordHeaderSize + header.length;
  return {};
}

std::error_code EncodeLogRecord(LogRecord record, Checksum checksum, std::string& bytes) {
  if (!detail::ValidLogRecord(record, checksum)) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  std::string encoded(detail::kRecordHeaderSize, '\0');
  auto* header = encoded.data();
  WriteNetworkOrder(static_cast<uint64_t>(record.term), header);
  header[8] = static_cast<char>(record.type);
  header[9] = static_cast<char>(checksum);
  WriteNetworkOrder(static_cast<uint32_t>(record.payload.size()), header + 12);
  WriteNetworkOrder(Sum(checksum, record.payload), header + 16);
  WriteNetworkOrder(Sum(checksum, std::string_view{encoded}.substr(0, 20)), header + 20);

  encoded.append(record.payload);
  bytes = std::move(encoded);
  return {};
}

}  // namespace quorumkit::braft
