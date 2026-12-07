#ifndef QUORUMKIT_BRAFT_FILE_PIECES_HPP
#define QUORUMKIT_BRAFT_FILE_PIECES_HPP

#include <cstdint>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace quorumkit::braft {

struct FilePiece {
  uint64_t offset;
  std::string_view data;
};

// Encode a contiguous file range as a braft file attachment.
[[nodiscard]] std::error_code EncodeFilePiece(FilePiece piece, std::string& attachment);

// Decode ordered, nonoverlapping pieces within the returned file range. The
// data aliases the attachment. Ranges between pieces are sparse holes.
[[nodiscard]] std::error_code DecodeFilePieces(std::string_view attachment, uint64_t offset, uint64_t read_size,
                                               std::vector<FilePiece>& pieces);

}  // namespace quorumkit::braft

#endif
