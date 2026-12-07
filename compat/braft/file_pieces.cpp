#include "quorumkit/braft/file_pieces.hpp"

#include <limits>
#include <utility>

#include "network_bytes.hpp"

namespace quorumkit::braft {
namespace {

constexpr std::size_t kHeaderSize = sizeof(uint64_t) + sizeof(uint32_t);

std::error_code InvalidRange() { return std::make_error_code(std::errc::illegal_byte_sequence); }

}  // namespace

std::error_code EncodeFilePiece(FilePiece piece, std::string& attachment) {
  if (piece.data.size() > std::numeric_limits<uint32_t>::max() ||
      piece.data.size() > std::numeric_limits<uint64_t>::max() - piece.offset) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  if (piece.data.empty()) {
    attachment.clear();
    return {};
  }

  std::string bytes(kHeaderSize, '\0');
  detail::WriteNetworkOrder(piece.offset, bytes.data());
  detail::WriteNetworkOrder(static_cast<uint32_t>(piece.data.size()), bytes.data() + sizeof(piece.offset));
  bytes.append(piece.data);
  attachment = std::move(bytes);
  return {};
}

std::error_code DecodeFilePieces(std::string_view attachment, uint64_t offset, uint64_t read_size,
                                 std::vector<FilePiece>& pieces) {
  if (read_size > std::numeric_limits<uint64_t>::max() - offset) {
    return InvalidRange();
  }

  const uint64_t end = offset + read_size;
  uint64_t previous = offset;
  std::vector<FilePiece> decoded;
  while (!attachment.empty()) {
    if (attachment.size() < kHeaderSize) {
      return InvalidRange();
    }

    const auto start = detail::ReadNetworkOrder<uint64_t>(attachment.substr(0, sizeof(uint64_t)));
    const auto size = detail::ReadNetworkOrder<uint32_t>(attachment.substr(sizeof(uint64_t), sizeof(uint32_t)));
    attachment.remove_prefix(kHeaderSize);
    if (start < previous || start > end || size == 0 || size > end - start || size > attachment.size()) {
      return InvalidRange();
    }

    decoded.push_back({.offset = start, .data = attachment.substr(0, size)});
    attachment.remove_prefix(size);
    previous = start + size;
  }

  pieces = std::move(decoded);
  return {};
}

}  // namespace quorumkit::braft
