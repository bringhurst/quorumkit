#include "quorumkit/braft/segment_log.hpp"

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <memory>
#include <span>
#include <utility>
#include <vector>

#include "quorumkit/braft/log_metadata.hpp"
#include "record_format.hpp"
#include "segment_records.hpp"
#include "storage/file.hpp"

namespace quorumkit::braft {
namespace {

using detail::ClosedSegmentName;
using detail::Corruption;
using detail::File;
using detail::OpenSegmentName;
using detail::ReadSegmentRecord;
using detail::ReadSegmentSize;
using detail::RecordLocation;
using detail::SysError;

constexpr int64_t kMaxIndex = std::numeric_limits<int64_t>::max();
constexpr std::string_view kClosedPrefix = "log_";
constexpr std::string_view kOpenPrefix = "log_inprogress_";
constexpr std::size_t kIndexWidth = 20;
constexpr int kOpenFlags = O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;

struct Segment {
  std::string name;
  int64_t first = 0;
  std::optional<int64_t> closed_last;
  off_t bytes = 0;
  std::vector<RecordLocation> records;
  std::optional<uint64_t> prior_bytes = 0;  // Visible bytes in earlier segments.

  int64_t Last() const { return first - 1 + static_cast<int64_t>(records.size()); }

  // A prefix cut can hide the early records in the first live file.
  // Subtract their offset before charging this file to the voter.
  std::optional<uint64_t> BytesThrough(int64_t visible, int64_t index) const {
    if (!prior_bytes || records.empty()) return prior_bytes;
    const auto start = records.at(std::max(visible, first) - first).offset;
    const auto end = index == Last() ? bytes : records.at(index - first + 1).offset;
    const auto count = static_cast<uint64_t>(end - start);
    if (count > UINT64_MAX - *prior_bytes) return std::nullopt;
    return *prior_bytes + count;
  }
};

// Replay usually asks for the next record in the same file. Keep one
// descriptor between reads. A successful read still needs the named
// file and a fresh check of the record at its indexed offset.
struct SegmentReader {
  File file{-1};
  int64_t next = 0;
  dev_t device{};
  ino_t inode{};

  std::error_code Open(int directory, const Segment& segment, int64_t index) {
    struct stat info{};
    if (next == index) {
      if (fstatat(directory, segment.name.c_str(), &info, AT_SYMLINK_NOFOLLOW) < 0) {
        return SysError();
      }

      if (info.st_dev == device && info.st_ino == inode) {
        return {};
      }
    }

    // Drop the old descriptor first. A seek needs only one open file.
    file = File{-1};
    file = File{openat(directory, segment.name.c_str(), kOpenFlags | O_RDONLY)};
    if (file.Get() < 0) {
      return SysError();
    }

    // A read at the tip will close the descriptor immediately.
    if (index < segment.Last()) {
      if (fstat(file.Get(), &info) < 0) {
        return SysError();
      }

      device = info.st_dev;
      inode = info.st_ino;
    }

    return {};
  }
};

std::string IndexName(int64_t index) {
  const auto number = std::to_string(index);
  return std::string(kIndexWidth - number.size(), '0') + number;
}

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

std::error_code ListSegments(const std::filesystem::path& directory, std::vector<Segment>& segments,
                             uint64_t* other_names = nullptr) {
  std::error_code ec;
  std::filesystem::directory_iterator it(directory, ec);
  for (; !ec && it != std::filesystem::directory_iterator{}; it.increment(ec)) {
    const auto name = it->path().filename().string();
    const std::string_view view = name;
    if (view == "log_meta") continue;
    if (!view.starts_with(kClosedPrefix) || view.ends_with(".tmp")) {
      // The marker cannot establish ownership of an unrelated name.
      // Count it for inspection without opening it or following a link.
      if (other_names) ++*other_names;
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

}  // namespace

namespace detail {

std::string OpenSegmentName(int64_t first) { return std::string{kOpenPrefix} + IndexName(first); }

std::string ClosedSegmentName(int64_t first, int64_t last) {
  return std::string{kClosedPrefix} + IndexName(first) + "_" + IndexName(last);
}

std::error_code ReadSegmentSize(int fd, SegmentUse use, off_t& size) {
  struct stat info{};
  if (fstat(fd, &info) < 0) {
    return SysError();
  }

  // Recovery may trim even a closed segment during suffix repair.
  // Check the open descriptor before the first edit to any segment.
  if (!S_ISREG(info.st_mode) || info.st_size < 0 || (use == SegmentUse::kLog && info.st_nlink != 1)) {
    return Corruption();
  }

  size = info.st_size;
  return {};
}

// Recovery and indexed reads must reject the same malformed records.
// Only the source of the bytes differs between the two paths.
template <class Read>
static std::error_code ReadRecord(Read read, off_t bytes, std::size_t max_entry_bytes, off_t& offset,
                                  StoredLogRecord& record) {
  if (bytes - offset < static_cast<off_t>(detail::kRecordHeaderSize)) {
    return std::make_error_code(std::errc::no_message);
  }

  std::array<char, detail::kRecordHeaderSize> raw;
  if (auto ec = read(offset, raw)) {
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
  if (auto ec = read(payload_offset, record.payload)) {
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

std::error_code ReadSegmentRecord(int fd, off_t bytes, std::size_t max_entry_bytes, off_t& offset,
                                  StoredLogRecord& record) {
  const auto read = [fd](off_t at, std::span<char> data) { return ReadAt(fd, at, data); };
  return ReadRecord(read, bytes, max_entry_bytes, offset, record);
}

std::error_code ScanSegmentRecords(int fd, SegmentUse use, int64_t first, std::optional<int64_t> closed_last,
                                   std::size_t max_entry_bytes, std::vector<RecordLocation>& records, off_t& bytes) {
  off_t size = 0;
  if (auto ec = ReadSegmentSize(fd, use, size)) {
    return ec;
  }

  // The scan reads consecutive headers and payloads. Fill one window
  // for many terms. A header or a payload can span two windows.
  constexpr off_t window = 64 * 1024;
  const auto capacity = static_cast<std::size_t>(std::min(size, window));
  auto buffer = std::make_unique_for_overwrite<char[]>(capacity);
  std::span<const char> pending;
  const auto read = [&](off_t at, std::span<char> out) -> std::error_code {
    while (!out.empty()) {
      if (pending.empty()) {
        // Read large payloads straight into the caller's storage.
        if (out.size() >= capacity) {
          return ReadAt(fd, at, out);
        }

        const auto count = static_cast<std::size_t>(std::min(size - at, window));
        std::span<char> block(buffer.get(), count);
        if (auto ec = ReadAt(fd, at, block)) {
          return ec;
        }

        pending = block;
      }

      const auto bytes = std::min(pending.size(), out.size());
      std::copy_n(pending.begin(), bytes, out.begin());
      pending = pending.subspan(bytes);
      out = out.subspan(bytes);
      at += static_cast<off_t>(bytes);
    }

    return {};
  };

  auto last = first - 1;
  StoredLogRecord record;
  off_t offset = 0;
  while (offset < size) {
    const auto start = offset;
    if (auto ec = ReadRecord(read, size, max_entry_bytes, offset, record)) {
      if (ec != std::errc::no_message) {
        return ec;
      }

      if (closed_last) {
        return Corruption();
      }

      break;
    }

    if (last == kMaxIndex || (closed_last && last == *closed_last) ||
        (!records.empty() && records.back().term > record.term)) {
      return Corruption();
    }

    records.push_back({.offset = start, .term = record.term, .type = record.type});
    ++last;
  }

  if (closed_last && *closed_last != last) {
    return Corruption();
  }

  bytes = offset;
  return {};
}

}  // namespace detail

namespace {

std::error_code ScanSegment(int dir, std::size_t max_entry_bytes, Segment& segment) {
  File file{openat(dir, segment.name.c_str(), kOpenFlags | O_RDONLY)};
  if (file.Get() < 0) {
    return SysError();
  }

  return detail::ScanSegmentRecords(file.Get(), detail::SegmentUse::kLog, segment.first, segment.closed_last,
                                    max_entry_bytes, segment.records, segment.bytes);
}

std::error_code TrimOpenSegment(int dir, const Segment& segment, off_t keep_bytes) {
  File file{openat(dir, segment.name.c_str(), kOpenFlags | O_RDWR)};
  if (file.Get() < 0) {
    return SysError();
  }

  off_t bytes = 0;
  if (auto ec = ReadSegmentSize(file.Get(), detail::SegmentUse::kLog, bytes)) {
    return ec;
  }

  if (bytes < keep_bytes) {
    return Corruption();
  }

  if (bytes > keep_bytes && ftruncate(file.Get(), keep_bytes) < 0) {
    return SysError();
  }

  return detail::SyncFile(file.Get());
}

// Index all complete records before deciding what to do with a short
// tail. A missing log_meta is legal only in an empty directory.
std::error_code ScanLog(const std::filesystem::path& path, int directory, std::size_t max_entry_bytes,
                        std::optional<int64_t>& first_index, std::vector<Segment>& segments,
                        std::vector<Segment>& obsolete, uint64_t* other_names = nullptr) {
  if (auto ec = LoadFirstLogIndex(path, first_index)) {
    return ec;
  }

  std::vector<Segment> files;
  if (auto ec = ListSegments(path, files, other_names)) {
    return ec;
  }

  if (!first_index) {
    if (!files.empty()) {
      return Corruption();
    }

    return {};
  }

  const auto first = *first_index;
  for (std::size_t i = 0; i < files.size(); ++i) {
    auto& segment = files[i];
    if (segment.closed_last && *segment.closed_last < first) {
      // The writer lease keeps these names stable during recovery.
      // An old file needs no record scan. Never follow a link here.
      struct stat info{};
      if (fstatat(directory, segment.name.c_str(), &info, AT_SYMLINK_NOFOLLOW) < 0) {
        return SysError();
      }
      if (!S_ISREG(info.st_mode) || info.st_nlink != 1) {
        return Corruption();
      }

      obsolete.push_back(std::move(segment));
      continue;
    }

    if (!segment.closed_last && i + 1 != files.size()) {
      return Corruption();
    }

    if (auto ec = ScanSegment(directory, max_entry_bytes, segment)) {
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

  return {};
}

bool AddBytes(uint64_t& total, uint64_t count) {
  if (count > UINT64_MAX - total) {
    return false;
  }
  total += count;
  return true;
}

std::error_code MeasureSegment(int directory, const Segment& segment, bool obsolete, detail::LogPositions positions,
                               detail::LogInventory& report) {
  struct stat info{};
  if (fstatat(directory, segment.name.c_str(), &info, AT_SYMLINK_NOFOLLOW) < 0) {
    return SysError();
  }
  if (!S_ISREG(info.st_mode) || info.st_size < segment.bytes || info.st_blocks < 0) {
    return Corruption();
  }

  // Linux and macOS report st_blocks in units of 512 bytes. A sparse
  // file can use fewer blocks than its length would suggest.
  const auto blocks = static_cast<uint64_t>(info.st_blocks);
  const auto overflow = std::make_error_code(std::errc::value_too_large);
  if (blocks > UINT64_MAX / 512 || !AddBytes(report.allocated_bytes, blocks * 512)) {
    return overflow;
  }

  const auto size = static_cast<uint64_t>(info.st_size);
  if (obsolete) {
    ++report.obsolete_files;
    return AddBytes(report.obsolete_bytes, size) ? std::error_code{} : overflow;
  }

  const auto bytes = static_cast<uint64_t>(segment.bytes);
  if (!AddBytes(report.tail_bytes, size - bytes)) {
    return overflow;
  }
  if (segment.records.empty()) {
    return {};
  }

  // The first live record may be in the middle of a segment. Recovery
  // must keep that file until its last record also falls below first.
  const auto start = static_cast<uint64_t>(segment.first);
  const auto live = std::max(report.first, start);
  const auto& record = segment.records.at(live - start);
  const auto overlap = static_cast<uint64_t>(record.offset);
  if (!AddBytes(report.overlap_bytes, overlap) || !AddBytes(report.live_bytes, bytes - overlap)) {
    return overflow;
  }

  if (live == report.first) {
    report.first_term = record.term;
  }
  report.last = static_cast<uint64_t>(segment.Last());
  report.last_term = segment.records.back().term;

  if (live <= positions.cut && positions.cut <= report.last) {
    report.cut_term = segment.records.at(positions.cut - start).term;
  }
  if (positions.receipt && live <= *positions.receipt && *positions.receipt <= report.last) {
    report.receipt_term = segment.records.at(*positions.receipt - start).term;
  }
  return {};
}

}  // namespace

std::error_code detail::InspectSegments(const std::filesystem::path& path, int directory, std::size_t max_entry_bytes,
                                        LogPositions positions, LogInventory& out) {
  std::optional<int64_t> first;
  std::vector<Segment> segments, obsolete;
  LogInventory report;
  if (auto ec = ScanLog(path, directory, max_entry_bytes, first, segments, obsolete, &report.other_names)) {
    return ec;
  }
  if (!first) {
    return Corruption();
  }

  report.first = static_cast<uint64_t>(*first);
  report.last = report.first - 1;
  for (const auto& segment : obsolete) {
    if (auto ec = MeasureSegment(directory, segment, true, positions, report)) {
      return ec;
    }
  }
  for (const auto& segment : segments) {
    // A crash can leave the old open file below the new first index.
    const bool stale = segment.first < *first && segment.Last() < *first;
    if (auto ec = MeasureSegment(directory, segment, stale, positions, report)) {
      return ec;
    }
  }

  out = report;
  return {};
}

std::error_code detail::InspectLog(const std::filesystem::path& path, int directory, std::size_t max_entry_bytes,
                                   uint64_t& last) {
  std::optional<int64_t> first;
  std::vector<Segment> segments, obsolete;
  if (auto ec = ScanLog(path, directory, max_entry_bytes, first, segments, obsolete)) {
    return ec;
  }
  if (!first) {
    return Corruption();
  }

  // A crash can leave the old open segment in place after a snapshot
  // moved the start of the log. Recovery would unlink that segment.
  const auto cut = *first - 1;
  last = static_cast<uint64_t>(segments.empty() ? cut : std::max(cut, segments.back().Last()));
  return {};
}

struct SegmentLog::Impl {
  Impl(const std::filesystem::path& log_path, Options opts)
      : path(log_path), directory(open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC)), options(opts) {}

  std::error_code Recover() {
    std::optional<int64_t> first_index;
    std::vector<Segment> obsolete;
    if (auto ec = ScanLog(path, directory.Get(), options.max_entry_bytes, first_index, segments, obsolete)) {
      return ec;
    }
    if (!first_index) {
      return SaveFirstLogIndex(path, first);
    }

    first = *first_index;
    if (!segments.empty() && !segments.back().closed_last) {
      auto& open = segments.back();
      if (open.Last() < first && open.first < first) {
        obsolete.push_back(std::move(open));
        segments.pop_back();
      } else if (auto ec = TrimOpenSegment(directory.Get(), open, open.bytes)) {
        return ec;
      }
    }

    // A crash can leave a new log_meta and the entire old prefix.
    // Finish syncing the live log and its marker before deleting any
    // file. A second crash can leave the rest for the next open.
    if (auto ec = detail::SyncDirectory(directory.Get())) {
      return ec;
    }
    for (const auto& segment : obsolete) {
      if (auto ec = Remove(segment)) {
        return ec;
      }
    }

    CountBytes();
    return {};
  }

  // Only recovery and a new first index can change the starting count
  // of a surviving segment. A suffix replacement removes all later files.
  void CountBytes() {
    std::optional<uint64_t> prior = 0;
    for (auto& segment : segments) {
      segment.prior_bytes = prior;
      prior = segment.BytesThrough(first, segment.Last());
    }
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

  std::error_code Remove(const Segment& segment) const {
    if (unlinkat(directory.Get(), segment.name.c_str(), 0) < 0) {
      return SysError();
    }

    return detail::SyncDirectory(directory.Get());
  }

  std::error_code Rename(Segment& segment, std::string name, std::optional<int64_t> closed_last) const {
    if (renameat(directory.Get(), segment.name.c_str(), directory.Get(), name.c_str()) < 0) {
      return SysError();
    }

    segment.name = std::move(name);
    segment.closed_last = closed_last;
    return detail::SyncDirectory(directory.Get());
  }

  std::error_code Truncate(int64_t keep_through) {
    while (!segments.empty() && segments.back().first > keep_through) {
      if (auto ec = Remove(segments.back())) {
        return ec;
      }

      segments.pop_back();
    }

    if (segments.empty() || Last() == keep_through) {
      return {};
    }

    auto& segment = segments.back();
    if (keep_through < first) {
      if (auto ec = Remove(segment)) {
        return ec;
      }

      segments.pop_back();
      return {};
    }

    if (segment.closed_last) {
      if (auto ec = Rename(segment, OpenSegmentName(segment.first), std::nullopt)) {
        return ec;
      }
    }

    const auto count = static_cast<std::size_t>(keep_through - segment.first + 1);
    const auto bytes = segment.records[count].offset;
    if (auto ec = TrimOpenSegment(directory.Get(), segment, bytes)) {
      return ec;
    }

    segment.bytes = bytes;
    segment.records.resize(count);
    return {};
  }

  bool SegmentFull(const Segment& segment) const {
    return static_cast<uint64_t>(segment.bytes) >= options.segment_bytes;
  }

  std::error_code Append(std::span<const LogRecord> records) {
    std::string bytes;
    while (!records.empty()) {
      if (!segments.empty() && !segments.back().closed_last && SegmentFull(segments.back())) {
        auto& segment = segments.back();
        const auto end = segment.Last();
        if (auto ec = Rename(segment, ClosedSegmentName(segment.first, end), end)) {
          return ec;
        }
      }

      const bool create = segments.empty() || segments.back().closed_last.has_value();
      if (create) {
        Segment segment;
        segment.first = Last() + 1;
        segment.name = OpenSegmentName(segment.first);
        if (!segments.empty()) {
          segment.prior_bytes = segments.back().BytesThrough(first, Last());
        }
        segments.push_back(std::move(segment));
      }

      auto& segment = segments.back();
      const int flags = kOpenFlags | O_WRONLY | O_APPEND | (create ? O_CREAT | O_EXCL : 0);
      File file{openat(directory.Get(), segment.name.c_str(), flags, 0644)};
      if (file.Get() < 0) {
        return SysError();
      }

      do {
        if (auto ec = EncodeLogRecord(records.front(), options.checksum, bytes)) {
          return ec;
        }

        if (bytes.size() > static_cast<uint64_t>(std::numeric_limits<off_t>::max() - segment.bytes)) {
          return std::make_error_code(std::errc::file_too_large);
        }

        if (auto ec = detail::WriteAll(file.Get(), bytes)) {
          return ec;
        }

        segment.records.push_back(
            {.offset = segment.bytes, .term = records.front().term, .type = records.front().type});
        segment.bytes += static_cast<off_t>(bytes.size());
        records = records.subspan(1);
      } while (!records.empty() && !SegmentFull(segment));

      if (auto ec = detail::SyncFile(file.Get())) {
        return ec;
      }

      if (create) {
        if (auto ec = detail::SyncDirectory(directory.Get())) {
          return ec;
        }
      }
    }

    return {};
  }

  std::filesystem::path path;
  File directory;
  Options options;
  int64_t first = 1;
  std::vector<Segment> segments;
  SegmentReader reader;
  bool failed = false;
};

SegmentLog::SegmentLog(std::unique_ptr<Impl> impl) : impl_{std::move(impl)} {}
SegmentLog::~SegmentLog() = default;

std::unique_ptr<SegmentLog> SegmentLog::Open(const std::filesystem::path& directory, Options options,
                                             std::error_code& ec) {
  if (options.segment_bytes == 0 || !detail::ValidLogRecord({1, EntryType::kNoOp, {}}, options.checksum)) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return nullptr;
  }

  auto impl = std::make_unique<Impl>(directory, options);
  if (impl->directory.Get() < 0 || impl->directory.Lock(LOCK_EX | LOCK_NB) < 0) {
    ec = SysError();
    return nullptr;
  }

  if (options.require_empty) {
    // An earlier open may have initialized the index without writing
    // any entries. Do not repair or open segment files for bootstrap.
    const std::filesystem::directory_iterator end;
    for (std::filesystem::directory_iterator it(directory, ec); !ec && it != end; it.increment(ec)) {
      if (it->path().filename() != "log_meta" || !std::filesystem::is_regular_file(it->symlink_status(ec))) {
        if (!ec) {
          ec = std::make_error_code(std::errc::directory_not_empty);
        }

        return nullptr;
      }
    }

    if (ec) {
      return nullptr;
    }
  }

  ec = impl->Recover();
  if (ec) {
    return nullptr;
  }

  if (options.require_empty && impl->first != 1) {
    ec = std::make_error_code(std::errc::directory_not_empty);
    return nullptr;
  }

  return std::unique_ptr<SegmentLog>{new SegmentLog(std::move(impl))};
}

int64_t SegmentLog::FirstIndex() const { return impl_->first; }
int64_t SegmentLog::LastIndex() const { return impl_->Last(); }

std::optional<int64_t> SegmentLog::Term(int64_t index) const {
  if (impl_->failed) {
    return std::nullopt;
  }

  const auto* segment = impl_->Find(index);
  if (segment == nullptr) {
    return std::nullopt;
  }

  return segment->records[index - segment->first].term;
}

std::optional<EntryType> SegmentLog::Type(int64_t index) const {
  if (impl_->failed) {
    return std::nullopt;
  }

  const auto* segment = impl_->Find(index);
  if (segment == nullptr) {
    return std::nullopt;
  }

  return segment->records[index - segment->first].type;
}

std::optional<uint64_t> SegmentLog::BytesThrough(int64_t index) const {
  if (impl_->failed) return std::nullopt;
  if (index == FirstIndex() - 1) return 0;

  const auto* segment = impl_->Find(index);
  if (!segment) return std::nullopt;
  return segment->BytesThrough(FirstIndex(), index);
}

std::error_code SegmentLog::Read(int64_t index, StoredLogRecord& record) const {
  if (impl_->failed) {
    return std::make_error_code(std::errc::state_not_recoverable);
  }

  // Release the file on any error, on the last record or before the
  // next mutation. No reader can outlive a cut or a segment rotation.
  auto reader = std::exchange(impl_->reader, {});
  const auto* segment = impl_->Find(index);
  if (segment == nullptr) {
    return std::make_error_code(std::errc::no_such_file_or_directory);
  }

  if (auto ec = reader.Open(impl_->directory.Get(), *segment, index)) {
    return ec;
  }

  const auto& location = segment->records[index - segment->first];
  auto offset = location.offset;
  StoredLogRecord data;
  if (auto ec = ReadSegmentRecord(reader.file.Get(), segment->bytes, impl_->options.max_entry_bytes, offset, data)) {
    return ec;
  }

  if (data.term != location.term || data.type != location.type) {
    return Corruption();
  }

  if (index < segment->Last()) {
    reader.next = index + 1;
    impl_->reader = std::move(reader);
  }

  record = std::move(data);
  return {};
}

std::error_code SegmentLog::ReplaceSuffix(int64_t keep_through, std::span<const LogRecord> records) {
  if (impl_->failed) {
    return std::make_error_code(std::errc::state_not_recoverable);
  }

  if (keep_through < FirstIndex() - 1 || keep_through > LastIndex() ||
      records.size() > static_cast<uint64_t>(kMaxIndex - keep_through)) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  int64_t previous = Term(keep_through).value_or(0);
  for (const auto& record : records) {
    if (record.term < previous || record.payload.size() > impl_->options.max_entry_bytes ||
        !detail::ValidLogRecord(record, impl_->options.checksum)) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    previous = record.term;
  }

  impl_->reader = {};
  impl_->failed = true;
  if (keep_through != LastIndex()) {
    if (auto ec = impl_->Truncate(keep_through)) {
      return ec;
    }
  }

  if (auto ec = impl_->Append(records)) {
    return ec;
  }

  impl_->failed = false;
  return {};
}

std::error_code SegmentLog::CompactPrefix(int64_t first_index) {
  if (impl_->failed) {
    return std::make_error_code(std::errc::state_not_recoverable);
  }

  if (first_index < 1) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  if (first_index <= FirstIndex()) {
    return {};
  }

  impl_->reader = {};
  impl_->failed = true;
  if (auto ec = SaveFirstLogIndex(impl_->path, first_index)) {
    return ec;
  }

  auto& segments = impl_->segments;
  auto live = segments.begin();
  for (; live != segments.end() && live->Last() < first_index; ++live) {
    if (auto ec = impl_->Remove(*live)) {
      return ec;
    }
  }

  segments.erase(segments.begin(), live);
  impl_->first = first_index;
  impl_->CountBytes();
  impl_->failed = false;
  return {};
}

std::error_code SegmentLog::Reset(int64_t first_index) {
  if (impl_->failed) {
    return std::make_error_code(std::errc::state_not_recoverable);
  }

  if (first_index < 1) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  impl_->reader = {};
  impl_->failed = true;
  std::vector<Segment> files;
  if (auto ec = ListSegments(impl_->path, files)) {
    return ec;
  }

  // Moving the first index backwards can expose an old prefix again.
  // Check the directory for files outside the live index too.
  for (auto it = files.rbegin(); it != files.rend(); ++it) {
    if (auto ec = impl_->Remove(*it)) {
      return ec;
    }
  }

  if (auto ec = SaveFirstLogIndex(impl_->path, first_index)) {
    return ec;
  }

  impl_->segments.clear();
  impl_->first = first_index;
  impl_->failed = false;
  return {};
}

}  // namespace quorumkit::braft
