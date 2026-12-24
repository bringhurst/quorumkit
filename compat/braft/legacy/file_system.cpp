#include <braft/file_system_adaptor.h>
#include <sys/stat.h>

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <filesystem>
#include <limits>
#include <new>
#include <string_view>
#include <utility>

#include "../storage/file.hpp"

namespace braft {
namespace {

bool ValidRange(off_t offset, size_t count) {
  return offset >= 0 && count <= static_cast<size_t>(std::numeric_limits<off_t>::max() - offset) &&
         count <= static_cast<size_t>(std::numeric_limits<ssize_t>::max());
}

}  // namespace

bool PosixDirReader::is_valid() const { return _dir_reader.IsValid(); }

bool PosixDirReader::next() {
  while (_dir_reader.Next()) {
    const std::string_view entry = name();
    if (entry != "." && entry != "..") {
      return true;
    }
  }

  return false;
}

const char* PosixDirReader::name() const { return _dir_reader.name(); }

PosixFileAdaptor::~PosixFileAdaptor() { (void)close(); }

ssize_t PosixFileAdaptor::write(const butil::IOBuf& data, off_t offset) {
  if (!ValidRange(offset, data.size())) {
    errno = EINVAL;
    return -1;
  }

  const auto blocks = data.backing_block_num();
  for (size_t i = 0; i < blocks; ++i) {
    const auto block = data.backing_block(i);
    if (auto error = quorumkit::braft::detail::WriteAt(_fd, offset, {block.data(), block.size()})) {
      errno = error.value();
      return -1;
    }

    offset += static_cast<off_t>(block.size());
  }

  return static_cast<ssize_t>(data.size());
}

ssize_t PosixFileAdaptor::read(butil::IOPortal* portal, off_t offset, size_t count) {
  if (!portal || !ValidRange(offset, count)) {
    errno = EINVAL;
    return -1;
  }

  size_t read = 0;
  while (read < count) {
    const auto bytes = portal->pappend_from_file_descriptor(_fd, offset + static_cast<off_t>(read), count - read);
    if (bytes < 0) {
      if (errno == EINTR) {
        continue;
      }
      return -1;
    }

    if (bytes == 0) {
      break;
    }

    read += static_cast<size_t>(bytes);
  }

  return static_cast<ssize_t>(read);
}

ssize_t PosixFileAdaptor::size() {
  struct stat info{};
  if (fstat(_fd, &info) < 0) {
    return -1;
  }

  if (info.st_size < 0 || info.st_size > std::numeric_limits<ssize_t>::max()) {
    errno = EOVERFLOW;
    return -1;
  }

  return static_cast<ssize_t>(info.st_size);
}

bool PosixFileAdaptor::sync() { return !quorumkit::braft::detail::SyncFile(_fd); }

bool PosixFileAdaptor::close() {
  const auto fd = std::exchange(_fd, -1);
  return fd < 0 || ::close(fd) == 0;
}

ssize_t BufferedSequentialReadFileAdaptor::read(butil::IOPortal* portal, off_t offset, size_t count) {
  if (_error) {
    errno = _error;
    return -1;
  }

  if (!portal || !ValidRange(offset, count) || offset < _buffer_offset ||
      static_cast<size_t>(offset - _buffer_offset) > _buffer_size) {
    errno = EINVAL;
    return -1;
  }

  const auto consumed = static_cast<size_t>(offset - _buffer_offset);
  _buffer.pop_front(std::min(consumed, _buffer.size()));
  _buffer_offset = offset;
  _buffer_size -= consumed;
  if (!_reach_file_eof && count > _buffer_size) {
    const auto needed = count - _buffer_size;
    butil::IOPortal bytes;
    size_t received = 0;
    errno = 0;
    if (do_read(&bytes, needed, &received) != 0) {
      _error = errno ? errno : EIO;
      errno = _error;
      return -1;
    }

    const off_t next = offset + static_cast<off_t>(_buffer_size);
    if (!ValidRange(next, received) || bytes.size() > received) {
      errno = _error = EIO;
      return -1;
    }

    // A read can report trailing holes without adding bytes to the portal.
    // Fill those holes only when there are more data bytes to append.
    if (!bytes.empty()) {
      if (_buffer.resize(_buffer_size) != 0) {
        errno = _error = ENOMEM;
        return -1;
      }

      _buffer.append(bytes);
    }

    _buffer_size += received;
    _reach_file_eof = received < needed;
  }

  const auto available = std::min(_buffer_size, count);
  _buffer.append_to(portal, std::min(_buffer.size(), available));
  return static_cast<ssize_t>(available);
}

ssize_t BufferedSequentialWriteFileAdaptor::write(const butil::IOBuf& data, off_t offset) {
  if (_error) {
    errno = _error;
    return -1;
  }

  const off_t next = _buffer_offset + static_cast<off_t>(_buffer_size);
  if (!ValidRange(offset, data.size()) || offset < next || (offset > next && !_buffer.empty())) {
    errno = EINVAL;
    return -1;
  }

  if (offset > next) {
    seek(offset);
  }

  _buffer.append(data);
  _buffer_size = _buffer.size();
  if (_buffer_size != 0) {
    size_t written = 0;
    errno = 0;
    if (do_write(_buffer, &written) != 0 || written > _buffer_size) {
      _error = errno ? errno : EIO;
      errno = _error;
      return -1;
    }

    _buffer_offset += static_cast<off_t>(written);
    _buffer_size -= written;
    _buffer.pop_front(written);
  }

  return static_cast<ssize_t>(data.size());
}

FileAdaptor* PosixFileSystemAdaptor::open(const std::string& path, int flags, const google::protobuf::Message*,
                                          butil::File::Error* error) {
  int fd;
  do {
    fd = ::open(path.c_str(), flags, 0644);
  } while (fd < 0 && errno == EINTR);

  if (fd < 0) {
    if (error) {
      *error = butil::File::OSErrorToFileError(errno);
    }
    return nullptr;
  }

  auto* opened = new (std::nothrow) PosixFileAdaptor(fd);
  if (!opened) {
    ::close(fd);
    errno = ENOMEM;
  }

  if (error) {
    *error = opened ? butil::File::FILE_OK : butil::File::FILE_ERROR_NO_MEMORY;
  }
  return opened;
}

bool PosixFileSystemAdaptor::delete_file(const std::string& path, bool recursive) {
  return butil::DeleteFile(butil::FilePath(path), recursive);
}

bool PosixFileSystemAdaptor::rename(const std::string& from, const std::string& to) {
  return ::rename(from.c_str(), to.c_str()) == 0;
}

bool PosixFileSystemAdaptor::link(const std::string& from, const std::string& to) {
  return ::link(from.c_str(), to.c_str()) == 0;
}

bool PosixFileSystemAdaptor::create_directory(const std::string& path, butil::File::Error* error, bool parents) {
  return butil::CreateDirectoryAndGetError(butil::FilePath(path), error, parents);
}

bool PosixFileSystemAdaptor::path_exists(const std::string& path) { return butil::PathExists(butil::FilePath(path)); }

bool PosixFileSystemAdaptor::directory_exists(const std::string& path) {
  return butil::DirectoryExists(butil::FilePath(path));
}

DirReader* PosixFileSystemAdaptor::directory_reader(const std::string& path) { return new PosixDirReader(path); }

FileSystemAdaptor* default_file_system() {
  static auto* const instance = [] {
    auto* fs = new PosixFileSystemAdaptor;
    fs->AddRef();
    return fs;
  }();
  return instance;
}

int file_error_to_os_error(butil::File::Error error) {
  switch (error) {
    case butil::File::FILE_OK:
      return 0;
    case butil::File::FILE_ERROR_IN_USE:
      return EAGAIN;
    case butil::File::FILE_ERROR_ACCESS_DENIED:
      return EACCES;
    case butil::File::FILE_ERROR_EXISTS:
      return EEXIST;
    case butil::File::FILE_ERROR_NOT_FOUND:
      return ENOENT;
    case butil::File::FILE_ERROR_TOO_MANY_OPENED:
      return EMFILE;
    case butil::File::FILE_ERROR_NO_MEMORY:
      return ENOMEM;
    case butil::File::FILE_ERROR_NO_SPACE:
      return ENOSPC;
    case butil::File::FILE_ERROR_NOT_A_DIRECTORY:
      return ENOTDIR;
    case butil::File::FILE_ERROR_IO:
      return EIO;
    default:
      return EINVAL;
  }
}

bool create_sub_directory(const std::string& parent, const std::string& child, FileSystemAdaptor* fs,
                          butil::File::Error* error) {
  const std::filesystem::path relative(child);
  using butil::File;
  if (relative.is_absolute() || child.find('\0') != std::string::npos) {
    if (error) {
      *error = File::FILE_ERROR_INVALID_URL;
    }
    return false;
  }

  for (const auto& part : relative) {
    if (part == "..") {
      if (error) {
        *error = File::FILE_ERROR_INVALID_URL;
      }
      return false;
    }
  }

  fs = fs ? fs : default_file_system();
  if (!fs->directory_exists(parent)) {
    if (error) {
      *error = File::FILE_ERROR_NOT_FOUND;
    }
    return false;
  }

  std::filesystem::path directory(parent);
  for (const auto& part : relative) {
    if (part.empty() || part == ".") {
      continue;
    }

    directory /= part;
    if (!fs->create_directory(directory.string(), error, false)) {
      return false;
    }
  }

  if (error) {
    *error = File::FILE_OK;
  }
  return true;
}

}  // namespace braft
