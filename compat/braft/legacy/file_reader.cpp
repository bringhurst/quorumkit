#include <braft/file_reader.h>
#include <fcntl.h>

#include <cerrno>
#include <filesystem>
#include <limits>
#include <mutex>
#include <utility>

namespace braft {
namespace {

bool ValidName(const std::string& name) {
  if (name.empty() || name.find('\0') != std::string::npos) {
    return false;
  }

  const std::filesystem::path path(name);
  if (path.is_absolute() || !path.has_filename()) {
    return false;
  }

  for (const auto& part : path) {
    if (part == "." || part == "..") {
      return false;
    }
  }

  return true;
}

}  // namespace

LocalDirReader::~LocalDirReader() {
  if (_current_file) {
    _current_file->close();
    delete _current_file;
  }

  if (_fs) {
    _fs->close_snapshot(_path);
  }
}

bool LocalDirReader::open() { return _fs && _fs->open_snapshot(_path); }

int LocalDirReader::read_file(butil::IOBuf* out, const std::string& filename, off_t offset, size_t max_count,
                              bool /*read_partly*/, size_t* read_count, bool* is_eof) const {
  return read_file_with_meta(out, filename, nullptr, offset, max_count, read_count, is_eof);
}

int LocalDirReader::read_file_with_meta(butil::IOBuf* out, const std::string& filename,
                                        google::protobuf::Message* file_meta, off_t offset, size_t max_count,
                                        size_t* read_count, bool* is_eof) const {
  if (!_fs || !out || !read_count || !is_eof || offset < 0 || max_count == 0 || !ValidName(filename) ||
      std::cmp_greater(max_count, std::numeric_limits<ssize_t>::max()) ||
      std::cmp_greater(max_count, std::numeric_limits<off_t>::max() - offset)) {
    return EINVAL;
  }

  std::unique_lock lock(_mutex);
  if (_is_reading) {
    return EAGAIN;
  }

  if (filename != _current_filename) {
    if (!_eof_reached || offset != 0) {
      return EINVAL;
    }

    if (_current_file) {
      _current_file->close();
      delete _current_file;
      _current_file = nullptr;
      _current_filename.clear();
    }

    auto error = butil::File::FILE_OK;
    _current_file = _fs->open(_path + "/" + filename, O_RDONLY | O_CLOEXEC, file_meta, &error);
    if (!_current_file) {
      return error == butil::File::FILE_OK ? EIO : file_error_to_os_error(error);
    }

    _current_filename = filename;
    _eof_reached = false;
  }

  _is_reading = true;
  lock.unlock();
  butil::IOPortal bytes;
  const auto count = _current_file->read(&bytes, offset, max_count);
  auto size = std::numeric_limits<ssize_t>::max();
  if (std::cmp_equal(count, max_count)) {
    size = _current_file->size();
  }

  lock.lock();
  _is_reading = false;
  if (count < 0 || size < 0 || std::cmp_greater(count, max_count) || std::cmp_greater(bytes.size(), count)) {
    return EIO;
  }

  _eof_reached = std::cmp_less(count, max_count) || size == offset + count;
  *is_eof = _eof_reached;
  *read_count = static_cast<size_t>(count);
  out->swap(bytes);
  return 0;
}

}  // namespace braft
