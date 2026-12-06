#include "quorumkit/braft/segment_log.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <utility>
#include <vector>

#include "file.hpp"
#include "quorumkit/braft/log_metadata.hpp"
#include "record_format.hpp"

namespace quorumkit::braft {
namespace {

using detail::Corruption;
using detail::File;
using detail::SysError;

constexpr int64_t kMaxIndex = std::numeric_limits<int64_t>::max();
constexpr std::string_view kClosedPrefix = "log_";
constexpr std::string_view kOpenPrefix = "log_inprogress_";
constexpr std::size_t kIndexWidth = 20;
constexpr int kOpenFlags = O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;

struct RecordLocation {
  off_t offset;
  int64_t term;
};

struct Segment {
  std::string name;
  int64_t first = 0;
  std::optional<int64_t> closed_last;
  off_t bytes = 0;
  std::vector<RecordLocation> records;

  int64_t Last() const { return first - 1 + static_cast<int64_t>(records.size()); }
};

bool ParseIndex(std::string_view digits, int64_t& index) {
  if (digits.size() != kIndexWidth) {
    return false;
  }

  const auto* end = digits.data() + digits.size();
  const auto result = std::from_chars(digits.data(), end, index);
  return result.ec == std::errc{} && result.ptr == end && index > 0;
}

bool ParseSegmentName(std::string_view name, Segment& segment) {
  if (name.starts_with(kOpenPrefix)) {
    return ParseIndex(name.substr(kOpenPrefix.size()), segment.first);
  }

  name.remove_prefix(kClosedPrefix.size());
  int64_t last = 0;
  if (name.size() != 2 * kIndexWidth + 1 || name[kIndexWidth] != '_' ||
      !ParseIndex(name.substr(0, kIndexWidth), segment.first) || !ParseIndex(name.substr(kIndexWidth + 1), last) ||
      last < segment.first) {
    return false;
  }

  segment.closed_last = last;
  return true;
}

std::error_code ListSegments(const std::filesystem::path& directory, std::vector<Segment>& segments) {
  std::error_code ec;
  std::filesystem::directory_iterator it(directory, ec);
  for (; !ec && it != std::filesystem::directory_iterator{}; it.increment(ec)) {
    const auto name = it->path().filename().string();
    const std::string_view view = name;
    if (!view.starts_with(kClosedPrefix) || view == "log_meta" || view.ends_with(".tmp")) {
      continue;
    }

    Segment segment;
    if (!ParseSegmentName(view, segment)) {
      return Corruption();
    }

    segment.name = name;
    segments.push_back(std::move(segment));
  }

  std::sort(segments.begin(), segments.end(), [](const auto& a, const auto& b) { return a.first < b.first; });
  return ec;
}

std::error_code FileSize(int fd, off_t& size) {
  struct stat info{};
  if (fstat(fd, &info) < 0) {
    return SysError();
  }

  if (!S_ISREG(info.st_mode) || info.st_size < 0) {
    return Corruption();
  }

  size = info.st_size;
  return {};
}

std::error_code ReadAt(int fd, off_t offset, std::span<char> data) {
  while (!data.empty()) {
    const auto count = pread(fd, data.data(), data.size(), offset);
    if (count < 0) {
      if (errno == EINTR) {
        continue;
      }

      return SysError();
    }

    if (count == 0) {
      return std::make_error_code(std::errc::io_error);
    }

    offset += count;
    data = data.subspan(static_cast<std::size_t>(count));
  }

  return {};
}

std::error_code ReadRecord(int fd, off_t bytes, std::size_t max_entry_bytes, off_t& offset, StoredLogRecord& record) {
  if (bytes - offset < static_cast<off_t>(detail::kRecordHeaderSize)) {
    return std::make_error_code(std::errc::no_message);
  }

  std::array<char, detail::kRecordHeaderSize> raw;
  if (auto ec = ReadAt(fd, offset, raw)) {
    return ec;
  }

  detail::RecordHeader header;
  if (auto ec = detail::DecodeRecordHeader({raw.data(), raw.size()}, header)) {
    return ec;
  }

  const auto payload_offset = offset + static_cast<off_t>(raw.size());
  if (bytes - payload_offset < header.length) {
    return std::make_error_code(std::errc::no_message);
  }

  if (header.length > max_entry_bytes) {
    return std::make_error_code(std::errc::message_size);
  }

  record.payload.resize(header.length);
  if (auto ec = ReadAt(fd, payload_offset, record.payload)) {
    return ec;
  }

  if (!detail::PayloadMatches(header, record.payload)) {
    return Corruption();
  }

  record.term = header.term;
  record.type = header.type;
  offset = payload_offset + header.length;
  return {};
}

std::error_code ScanSegment(int dir, std::size_t max_entry_bytes, Segment& segment) {
  File file{openat(dir, segment.name.c_str(), kOpenFlags | (segment.closed_last ? O_RDONLY : O_RDWR))};
  if (file.Get() < 0) {
    return SysError();
  }

  off_t bytes = 0;
  if (auto ec = FileSize(file.Get(), bytes)) {
    return ec;
  }

  StoredLogRecord record;
  off_t offset = 0;
  while (offset < bytes) {
    const auto start = offset;
    if (auto ec = ReadRecord(file.Get(), bytes, max_entry_bytes, offset, record)) {
      if (ec != std::errc::no_message) {
        return ec;
      }

      if (segment.closed_last) {
        return Corruption();
      }

      break;
    }

    if (segment.Last() == kMaxIndex || (segment.closed_last && segment.Last() == *segment.closed_last) ||
        (!segment.records.empty() && segment.records.back().term > record.term)) {
      return Corruption();
    }

    segment.records.push_back({.offset = start, .term = record.term});
  }

  if (segment.closed_last && *segment.closed_last != segment.Last()) {
    return Corruption();
  }

  segment.bytes = offset;
  return {};
}

std::error_code TrimOpenSegment(int dir, const Segment& segment) {
  File file{openat(dir, segment.name.c_str(), kOpenFlags | O_RDWR)};
  if (file.Get() < 0) {
    return SysError();
  }

  off_t bytes = 0;
  if (auto ec = FileSize(file.Get(), bytes)) {
    return ec;
  }

  if (bytes == segment.bytes) {
    return {};
  }

  if (bytes < segment.bytes) {
    return Corruption();
  }

  if (ftruncate(file.Get(), segment.bytes) < 0) {
    return SysError();
  }

  return detail::SyncFile(file.Get());
}

}  // namespace

struct SegmentLog::Impl {
  Impl(const std::filesystem::path& path, Options opts)
      : directory(open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)), options(opts) {}

  std::error_code Recover(const std::filesystem::path& path) {
    std::optional<int64_t> first_index;
    if (auto ec = LoadFirstLogIndex(path, first_index)) {
      return ec;
    }

    std::vector<Segment> files;
    if (auto ec = ListSegments(path, files)) {
      return ec;
    }

    if (!first_index) {
      if (!files.empty()) {
        return Corruption();
      }

      return SaveFirstLogIndex(path, first);
    }

    first = *first_index;
    for (std::size_t i = 0; i < files.size(); ++i) {
      auto& segment = files[i];
      if (segment.closed_last && *segment.closed_last < first) {
        continue;
      }

      if (!segment.closed_last && i + 1 != files.size()) {
        return Corruption();
      }

      if (auto ec = ScanSegment(directory.Get(), options.max_entry_bytes, segment)) {
        return ec;
      }

      if (segments.empty()) {
        if (segment.first > first) {
          return Corruption();
        }
      } else {
        const auto& previous = segments.back();
        if (previous.Last() == kMaxIndex || segment.first != previous.Last() + 1 ||
            (!segment.records.empty() && segment.records.front().term < previous.records.back().term)) {
          return Corruption();
        }
      }

      segments.push_back(std::move(segment));
    }

    if (!segments.empty() && !segments.back().closed_last) {
      const auto& open = segments.back();
      if (open.Last() < first && open.first < first) {
        if (unlinkat(directory.Get(), open.name.c_str(), 0) < 0) {
          return SysError();
        }

        segments.pop_back();
        return detail::SyncDirectory(directory.Get());
      }

      return TrimOpenSegment(directory.Get(), open);
    }

    return {};
  }

  const Segment* Find(int64_t index) const {
    if (index < first || segments.empty()) {
      return nullptr;
    }

    const auto after = std::upper_bound(segments.begin(), segments.end(), index,
                                        [](int64_t value, const Segment& segment) { return value < segment.first; });
    if (after == segments.begin()) {
      return nullptr;
    }

    const auto& segment = *(after - 1);
    return index <= segment.Last() ? &segment : nullptr;
  }

  int64_t Last() const { return segments.empty() ? first - 1 : segments.back().Last(); }

  File directory;
  Options options;
  int64_t first = 1;
  std::vector<Segment> segments;
};

SegmentLog::SegmentLog(std::unique_ptr<Impl> impl) : impl_{std::move(impl)} {}
SegmentLog::~SegmentLog() = default;

std::unique_ptr<SegmentLog> SegmentLog::Open(const std::filesystem::path& directory, Options options,
                                             std::error_code& ec) {
  auto impl = std::make_unique<Impl>(directory, options);
  if (impl->directory.Get() < 0 || flock(impl->directory.Get(), LOCK_EX | LOCK_NB) < 0) {
    ec = SysError();
    return nullptr;
  }

  ec = impl->Recover(directory);
  if (ec) {
    return nullptr;
  }

  return std::unique_ptr<SegmentLog>{new SegmentLog(std::move(impl))};
}

int64_t SegmentLog::FirstIndex() const { return impl_->first; }
int64_t SegmentLog::LastIndex() const { return impl_->Last(); }

std::optional<int64_t> SegmentLog::Term(int64_t index) const {
  const auto* segment = impl_->Find(index);
  if (segment == nullptr) {
    return std::nullopt;
  }

  return segment->records[index - segment->first].term;
}

std::error_code SegmentLog::Read(int64_t index, StoredLogRecord& record) const {
  const auto* segment = impl_->Find(index);
  if (segment == nullptr) {
    return std::make_error_code(std::errc::no_such_file_or_directory);
  }

  File file{openat(impl_->directory.Get(), segment->name.c_str(), kOpenFlags | O_RDONLY)};
  if (file.Get() < 0) {
    return SysError();
  }

  const auto& location = segment->records[index - segment->first];
  auto offset = location.offset;
  StoredLogRecord data;
  if (auto ec = ReadRecord(file.Get(), segment->bytes, impl_->options.max_entry_bytes, offset, data)) {
    return ec;
  }

  if (data.term != location.term) {
    return Corruption();
  }

  record = std::move(data);
  return {};
}

}  // namespace quorumkit::braft
