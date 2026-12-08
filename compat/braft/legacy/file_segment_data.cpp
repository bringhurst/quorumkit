#include <braft/util.h>

#include <array>
#include <cerrno>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>

#include "../network_bytes.hpp"

namespace braft {
namespace {

namespace wire = quorumkit::braft::detail;

using Header = std::array<char, sizeof(uint64_t) + sizeof(uint32_t)>;
constexpr auto kMaxOffset = std::numeric_limits<uint64_t>::max();
constexpr auto kMaxLength = std::numeric_limits<uint32_t>::max();

}  // namespace

void FileSegData::append(const butil::IOBuf& bytes, uint64_t offset) {
  if (bytes.empty()) {
    return;
  }

  if (&bytes == &_data || bytes.size() > kMaxLength || bytes.size() > kMaxOffset - offset) {
    errno = EINVAL;
    return;
  }

  const auto size = static_cast<uint32_t>(bytes.size());
  if (_seg_offset != 0 && offset == _seg_offset + _seg_len && size <= kMaxLength - _seg_len) {
    _seg_len += size;
  } else {
    close();
    const auto area = _data.reserve(Header{}.size());
    if (area == butil::IOBuf::INVALID_AREA) {
      errno = ENOMEM;
      return;
    }

    _seg_header = area;
    _seg_offset = offset;
    _seg_len = size;
  }

  _data.append(bytes);
}

void FileSegData::append(void* data, uint64_t offset, uint32_t length) {
  if (length == 0) {
    return;
  }

  if (!data || length > kMaxOffset - offset) {
    errno = EINVAL;
    return;
  }

  butil::IOBuf bytes;
  if (bytes.append(data, length) != 0) {
    errno = ENOMEM;
    return;
  }

  append(bytes, offset);
}

void FileSegData::close() {
  if (_seg_len == 0) {
    return;
  }

  Header header;
  wire::WriteNetworkOrder(_seg_offset, header.data());
  wire::WriteNetworkOrder(_seg_len, header.data() + sizeof(_seg_offset));
  if (_data.unsafe_assign(_seg_header, header.data()) != 0) {
    errno = EIO;
  }

  _seg_offset = 0;
  _seg_len = 0;
}

size_t FileSegData::next(uint64_t* offset, butil::IOBuf* bytes) {
  if (!offset || !bytes || bytes == &_data) {
    errno = EINVAL;
    return 0;
  }

  close();
  bytes->clear();
  if (_data.empty()) {
    return 0;
  }

  Header header;
  if (_data.cutn(header.data(), header.size()) != header.size()) {
    errno = EILSEQ;
    return 0;
  }

  const std::string_view packed(header.data(), header.size());
  const auto start = wire::ReadNetworkOrder<uint64_t>(packed.substr(0, sizeof(uint64_t)));
  const auto length = wire::ReadNetworkOrder<uint32_t>(packed.substr(sizeof(uint64_t)));
  if (length == 0 || length > _data.size() || length > kMaxOffset - start) {
    _data.clear();
    errno = EILSEQ;
    return 0;
  }

  *offset = start;
  return _data.cutn(bytes, length);
}

}  // namespace braft
