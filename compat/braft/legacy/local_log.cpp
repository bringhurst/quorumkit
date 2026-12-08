#include <braft/configuration_manager.h>
#include <braft/log_entry.h>
#include <fcntl.h>

#include <algorithm>
#include <cerrno>
#include <limits>
#include <mutex>
#include <span>
#include <string>
#include <utility>
#include <vector>

#include "../segment_storage.hpp"
#include "local_path.hpp"
#include "log_flags.hpp"
#include "log_storage.hpp"
#include "quorumkit/braft/segment_log.hpp"

namespace quorumkit::braft::legacy {
namespace {

namespace fs = std::filesystem;

constexpr int kDirectory = O_RDONLY | O_DIRECTORY | O_CLOEXEC;
constexpr auto kMaxIndex = std::numeric_limits<int64_t>::max();

std::error_code CheckLogPath(const fs::path& path, detail::MissingDirectory missing) {
  return detail::CheckStoragePaths({.log = path}, missing, {.hard_state = true});
}

detail::File OpenParent(const fs::path& path) {
  return detail::File(open(path.has_parent_path() ? path.parent_path().c_str() : ".", kDirectory));
}

int DecodeEntry(const SegmentLog& log, int64_t index, scoped_refptr<::braft::LogEntry>& entry) {
  StoredLogRecord record;
  if (auto ec = log.Read(index, record)) {
    return ec.value();
  }

  entry = new ::braft::LogEntry;
  entry->id = {index, record.term};
  switch (record.type) {
    case EntryType::kNoOp:
      entry->type = ::braft::ENTRY_TYPE_NO_OP;
      return 0;
    case EntryType::kData:
      entry->type = ::braft::ENTRY_TYPE_DATA;
      return entry->data.append(record.payload) == 0 ? 0 : ENOMEM;
    case EntryType::kConfiguration:
      entry->type = ::braft::ENTRY_TYPE_CONFIGURATION;
      if (entry->data.append(record.payload) != 0) {
        return ENOMEM;
      }

      const auto status = ::braft::parse_configuration_meta(entry->data, entry.get());
      entry->data.clear();
      return status.error_code();
  }

  return EILSEQ;
}

int LoadConfigurations(const SegmentLog& log, ::braft::ConfigurationManager& manager) {
  auto loaded = manager;
  for (auto index = log.FirstIndex(); index <= log.LastIndex(); ++index) {
    if (log.Type(index) == EntryType::kConfiguration) {
      scoped_refptr<::braft::LogEntry> entry;
      if (const int error = DecodeEntry(log, index, entry)) {
        return error;
      }

      if (loaded.add(::braft::ConfigurationEntry(*entry)) != 0) {
        return EINVAL;
      }
    }

    if (index == kMaxIndex) {
      break;
    }
  }

  manager = std::move(loaded);
  return 0;
}

int EncodeEntry(const ::braft::LogEntry& entry, std::string& payload, LogRecord& record) {
  if (entry.type == ::braft::ENTRY_TYPE_CONFIGURATION) {
    butil::IOBuf data;
    const auto status = ::braft::serialize_configuration_meta(&entry, data);
    if (!status.ok()) {
      return status.error_code();
    }

    payload = data.to_string();
    record = {entry.id.term, EntryType::kConfiguration, payload};
  } else if (entry.type == ::braft::ENTRY_TYPE_DATA) {
    payload = entry.data.to_string();
    record = {entry.id.term, EntryType::kData, payload};
  } else if (entry.type == ::braft::ENTRY_TYPE_NO_OP) {
    record = {entry.id.term, EntryType::kNoOp, {}};
  } else {
    return EINVAL;
  }

  return 0;
}

class LocalLog final : public ::braft::LogStorage {
 public:
  explicit LocalLog(fs::path directory) : path_(std::move(directory)) {}

  int init(::braft::ConfigurationManager* configurations) override {
    std::scoped_lock lock(mutex_);
    if (log_) {
      return EALREADY;
    }

    if (::braft::FLAGS_raft_max_segment_size < 0) {
      return EINVAL;
    }

    if (auto ec = CheckLogPath(path_, detail::MissingDirectory::kAllow)) {
      return ec.value();
    }

    std::error_code ec;
    if (::braft::FLAGS_raft_create_parent_directories) {
      fs::create_directories(path_, ec);
    } else {
      fs::create_directory(path_, ec);
    }

    if (ec || (ec = detail::CheckFlatMetadata(path_))) {
      return ec.value();
    }

    auto log = SegmentLog::Open(
        path_, {.segment_bytes = static_cast<std::size_t>(std::max(1, ::braft::FLAGS_raft_max_segment_size))}, ec);
    if (!log) {
      return ec.value();
    }

    auto parent = OpenParent(path_);
    if (parent.Get() < 0) {
      return errno;
    }

    if ((ec = detail::SyncDirectory(parent.Get()))) {
      return ec.value();
    }

    if (configurations) {
      if (const int error = LoadConfigurations(*log, *configurations)) {
        return error;
      }
    }

    log_ = std::move(log);
    return 0;
  }

  int64_t first_log_index() override {
    std::scoped_lock lock(mutex_);
    return log_ ? log_->FirstIndex() : 1;
  }

  int64_t last_log_index() override {
    std::scoped_lock lock(mutex_);
    return log_ ? log_->LastIndex() : 0;
  }

  ::braft::LogEntry* get_entry(int64_t index) override {
    std::scoped_lock lock(mutex_);
    scoped_refptr<::braft::LogEntry> entry;
    if (!log_ || DecodeEntry(*log_, index, entry) != 0) {
      return nullptr;
    }

    entry->AddRef();
    return entry.get();
  }

  int64_t get_term(int64_t index) override {
    std::scoped_lock lock(mutex_);
    return log_ ? log_->Term(index).value_or(0) : 0;
  }

  int append_entry(const ::braft::LogEntry* entry) override {
    std::scoped_lock lock(mutex_);
    return Append({&entry, 1});
  }

  int append_entries(const std::vector<::braft::LogEntry*>& entries, ::braft::IOMetric*) override {
    std::scoped_lock lock(mutex_);
    return Append(entries) == 0 ? static_cast<int>(entries.size()) : 0;
  }

  int truncate_prefix(int64_t first) override {
    std::scoped_lock lock(mutex_);
    return log_ ? log_->CompactPrefix(first).value() : EINVAL;
  }

  int truncate_suffix(int64_t last) override {
    std::scoped_lock lock(mutex_);
    return log_ ? log_->ReplaceSuffix(last, {}).value() : EINVAL;
  }

  int reset(int64_t first) override {
    std::scoped_lock lock(mutex_);
    return log_ ? log_->Reset(first).value() : EINVAL;
  }

  ::braft::LogStorage* new_instance(const std::string& path) const override {
    const auto local = LocalPath(path, "");
    return local ? CreateLocalLog(*local) : nullptr;
  }

  butil::Status gc_instance(const std::string& path) const override {
    const auto local = LocalPath(path, "");
    return local ? DestroyLocalLog(*local) : butil::Status{EINVAL, "Invalid log path"};
  }

 private:
  int Append(std::span<const ::braft::LogEntry* const> entries) {
    if (!log_ || entries.size() > static_cast<std::size_t>(std::numeric_limits<int>::max())) {
      return EINVAL;
    }

    const auto last = log_->LastIndex();
    if (entries.size() > static_cast<uint64_t>(kMaxIndex - last)) {
      return EINVAL;
    }

    std::vector<std::string> payloads(entries.size());
    std::vector<LogRecord> records(entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i) {
      if (!entries[i] || entries[i]->id.index != last + static_cast<int64_t>(i) + 1) {
        return EINVAL;
      }

      if (const int error = EncodeEntry(*entries[i], payloads[i], records[i])) {
        return error;
      }
    }

    return log_->ReplaceSuffix(last, records).value();
  }

  fs::path path_;
  std::mutex mutex_;
  std::unique_ptr<SegmentLog> log_;
};

}  // namespace

::braft::LogStorage* CreateLocalLog(const fs::path& path) { return new LocalLog(path); }

butil::Status DestroyLocalLog(const fs::path& path) {
  if (auto ec = CheckLogPath(path, detail::MissingDirectory::kAllow)) {
    return {ec.value(), "Invalid log path"};
  }

  std::error_code ec;
  const bool exists = fs::exists(path, ec);
  if (ec) {
    return {ec.value(), "Cannot find log directory"};
  }

  std::vector<detail::File> locks;
  if (exists && ((ec = detail::LockDirectory(path, locks)) || (ec = detail::CheckFlatMetadata(path)))) {
    return {ec.value(), "Cannot open log directory for removal"};
  }

  auto parent = OpenParent(path);
  if (parent.Get() < 0) {
    return !exists && errno == ENOENT ? butil::Status{} : butil::Status{errno, "Cannot open log parent"};
  }

  if (exists) {
    fs::remove_all(path, ec);
    if (ec) {
      return {ec.value(), "Cannot remove log directory"};
    }
  }

  ec = detail::SyncDirectory(parent.Get());
  return ec ? butil::Status{ec.value(), "Cannot sync log removal"} : butil::Status{};
}

}  // namespace quorumkit::braft::legacy
