#include <braft/log.h>
#include <butil/fd_guard.h>
#include <fcntl.h>

#include <cerrno>
#include <cstddef>
#include <filesystem>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "../segment_records.hpp"
#include "log_entry.hpp"

namespace braft {
namespace {

namespace compat = quorumkit::braft;
constexpr auto kMaxEntryBytes = compat::SegmentLog::Options{}.max_entry_bytes;

int LoadError(int error) {
  errno = error;
  return -1;
}

}  // namespace

std::string Segment::file_name() {
  return _is_open ? compat::detail::OpenSegmentName(_first_index)
                  : compat::detail::ClosedSegmentName(_first_index, last_index());
}

int Segment::load(ConfigurationManager* manager) {
  std::scoped_lock lock(_mutex);
  if (_fd >= 0) {
    return LoadError(EALREADY);
  }

  const auto last = last_index();
  if (_first_index <= 0 || (!_is_open && last < _first_index)) {
    return LoadError(EINVAL);
  }

  const auto path = std::filesystem::path(_path) / file_name();
  butil::fd_guard file(open(path.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK));
  if (file < 0) {
    return -1;
  }

  const auto closed_last = _is_open ? std::nullopt : std::optional{last};
  std::vector<compat::detail::RecordLocation> records;
  off_t bytes = 0;
  if (const auto error = compat::detail::ScanSegmentRecords(file, compat::detail::SegmentUse::kReader, _first_index,
                                                            closed_last, kMaxEntryBytes, records, bytes)) {
    return LoadError(error.value());
  }

  auto configurations = manager ? *manager : ConfigurationManager{};
  std::vector<std::pair<int64_t, int64_t>> offsets;
  offsets.reserve(records.size());
  for (const auto& record : records) {
    const auto index = _first_index + static_cast<int64_t>(offsets.size());
    if (record.type == compat::EntryType::kConfiguration) {
      auto offset = record.offset;
      compat::StoredLogRecord stored;
      if (const auto error = compat::detail::ReadSegmentRecord(file, bytes, kMaxEntryBytes, offset, stored)) {
        return LoadError(error.value());
      }

      scoped_refptr<LogEntry> entry;
      if (const auto error = compat::legacy::DecodeEntry(stored, index, entry)) {
        return LoadError(error);
      }

      if (configurations.add(ConfigurationEntry(*entry)) != 0) {
        return LoadError(EILSEQ);
      }
    }

    offsets.emplace_back(record.offset, record.term);
  }

  if (manager) {
    *manager = std::move(configurations);
  }

  _fd = file.release();
  _bytes = bytes;
  _offset_and_term = std::move(offsets);
  _last_index.store(_first_index - 1 + static_cast<int64_t>(_offset_and_term.size()), butil::memory_order_release);
  return 0;
}

LogEntry* Segment::get(int64_t index) const {
  std::scoped_lock lock(_mutex);
  if (_fd < 0 || index < _first_index || index > last_index()) {
    return nullptr;
  }

  auto [offset, term] = _offset_and_term[static_cast<std::size_t>(index - _first_index)];
  compat::StoredLogRecord record;
  if (compat::detail::ReadSegmentRecord(_fd, _bytes, kMaxEntryBytes, offset, record) || record.term != term) {
    return nullptr;
  }

  scoped_refptr<LogEntry> entry;
  if (compat::legacy::DecodeEntry(record, index, entry) != 0) {
    return nullptr;
  }

  entry->AddRef();
  return entry.get();
}

}  // namespace braft
