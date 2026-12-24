#include <braft/protobuf_file.h>
#include <fcntl.h>

#include <array>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <memory>
#include <typeinfo>

#include "../storage/file.hpp"
#include "../network_bytes.hpp"

namespace braft {
namespace {

namespace detail = quorumkit::braft::detail;
using Header = std::array<char, sizeof(uint32_t)>;
constexpr uint32_t kMaxLength = std::numeric_limits<int32_t>::max();

bool SyncParent(const std::string& path) {
  const auto parent = std::filesystem::path(path).parent_path();
  const detail::File directory(::open(parent.empty() ? "." : parent.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
  return directory.Get() >= 0 && !detail::SyncDirectory(directory.Get());
}

}  // namespace

ProtoBufFile::ProtoBufFile(const char* path, FileSystemAdaptor* fs) : ProtoBufFile(std::string(path), fs) {}

ProtoBufFile::ProtoBufFile(const std::string& path, FileSystemAdaptor* fs)
    : _path(path), _fs(fs ? fs : default_file_system()) {}

int ProtoBufFile::save(const google::protobuf::Message* message, bool sync) {
  if (!message || !message->IsInitialized() || message->ByteSizeLong() > kMaxLength) {
    return -1;
  }

  butil::IOBuf payload;
  {
    butil::IOBufAsZeroCopyOutputStream stream(&payload);
    if (!message->SerializeToZeroCopyStream(&stream)) {
      return -1;
    }
  }

  Header header;
  detail::WriteNetworkOrder(static_cast<uint32_t>(payload.size()), header.data());
  butil::IOBuf record;
  if (record.append(header.data(), header.size()) != 0) {
    return -1;
  }

  record.append(payload);
  const auto temp = _path + ".tmp";
  const auto* fs = _fs.get();
  const bool posix = typeid(*fs) == typeid(PosixFileSystemAdaptor);
  const auto flags = O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | (posix ? O_NOFOLLOW : 0);
  butil::File::Error error;
  const std::unique_ptr<FileAdaptor> file(_fs->open(temp, flags, nullptr, &error));
  if (!file) {
    return -1;
  }

  const bool written = file->write(record, 0) == static_cast<ssize_t>(record.size()) && (!sync || file->sync());
  const bool closed = file->close();
  if (!written || !closed || !_fs->rename(temp, _path)) {
    (void)_fs->delete_file(temp, false);
    return -1;
  }

  return sync && posix && !SyncParent(_path) ? -1 : 0;
}

int ProtoBufFile::load(google::protobuf::Message* message) {
  if (!message) {
    return -1;
  }

  butil::File::Error error;
  const std::unique_ptr<FileAdaptor, DestroyObj<FileAdaptor>> file(_fs->open(_path, O_RDONLY, nullptr, &error));
  if (!file) {
    return -1;
  }

  Header header;
  butil::IOPortal bytes;
  if (file->read(&bytes, 0, header.size()) != static_cast<ssize_t>(header.size()) ||
      bytes.copy_to(header.data(), header.size()) != header.size()) {
    return -1;
  }

  const auto length = detail::ReadNetworkOrder<uint32_t>({header.data(), header.size()});
  bytes.clear();
  if (length > kMaxLength || file->read(&bytes, header.size(), length) != static_cast<ssize_t>(length) ||
      bytes.size() != length) {
    return -1;
  }

  butil::IOBufAsZeroCopyInputStream stream(bytes);
  return message->ParseFromZeroCopyStream(&stream) ? 0 : -1;
}

}  // namespace braft
