#include "storage/segment_storage.hpp"

#include <fcntl.h>
#include <sys/file.h>

#include <algorithm>
#include <array>
#include <limits>
#include <utility>
#include <vector>

#include "configuration_record.hpp"
#include "entry_kind.hpp"
#include "hard_state_codec.hpp"
#include "merged_hard_state.hpp"
#include "peer_lists.hpp"
#include "quorumkit/braft/hard_state.hpp"
#include "segment_records.hpp"

namespace quorumkit::braft::detail {
namespace {

constexpr int kDirectory = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;
constexpr auto kMaxIndex = static_cast<uint64_t>(std::numeric_limits<int64_t>::max());
constexpr auto kMaxBytes = static_cast<std::size_t>(std::numeric_limits<int32_t>::max());

std::error_code EncodeRecord(raft::LogEntryView entry, std::size_t limit, std::string& configuration,
                             LogRecord& record) {
  if (entry.term == 0 || entry.term > kMaxIndex) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  if (entry.data.size() > limit) {
    return std::make_error_code(std::errc::message_size);
  }

  auto data = entry.data;
  if (entry.kind == raft::EntryKind::kConfiguration) {
    if (!data.empty() || entry.voters.empty() || !ValidPeers(entry.voters) || !ValidPeers(entry.old_voters)) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    if (auto ec = EncodeConfiguration(entry.voters, entry.old_voters, limit, configuration)) {
      return ec;
    }

    data = configuration;
  } else if (!entry.voters.empty() || !entry.old_voters.empty() ||
             (entry.kind != raft::EntryKind::kData && (entry.kind != raft::EntryKind::kNoOp || !data.empty()))) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  record = {.term = static_cast<int64_t>(entry.term), .type = ToEntryType(entry.kind), .payload = data};
  return {};
}

class SegmentStorage final : public raft::LogStorage {
 public:
  SegmentStorage(std::unique_ptr<SegmentLog> log, std::size_t max_bytes)
      : log_(std::move(log)), max_bytes_(std::min(kMaxBytes, max_bytes)) {}

  uint64_t FirstIndex() const override { return static_cast<uint64_t>(log_->FirstIndex()); }
  uint64_t LastIndex() const override { return static_cast<uint64_t>(log_->LastIndex()); }

  std::optional<uint64_t> BytesThrough(uint64_t index) const override {
    if (index > kMaxIndex) return std::nullopt;
    return log_->BytesThrough(static_cast<int64_t>(index));
  }

  std::optional<uint64_t> Term(uint64_t index) const override {
    if (index > kMaxIndex) {
      return std::nullopt;
    }

    const auto term = log_->Term(static_cast<int64_t>(index));
    return term ? std::optional{static_cast<uint64_t>(*term)} : std::nullopt;
  }

  std::optional<raft::EntryKind> Kind(uint64_t index) const override {
    if (index > kMaxIndex) {
      return std::nullopt;
    }

    const auto type = log_->Type(static_cast<int64_t>(index));
    return type ? std::optional{ToEntryKind(*type)} : std::nullopt;
  }

  std::error_code Read(uint64_t index, raft::LogEntry& entry) const override {
    if (index > kMaxIndex) {
      return std::make_error_code(std::errc::result_out_of_range);
    }

    StoredLogRecord record;
    if (auto ec = log_->Read(static_cast<int64_t>(index), record)) {
      return ec;
    }

    auto kind = ToEntryKind(record.type);
    raft::LogEntry decoded{.term = static_cast<uint64_t>(record.term), .kind = kind, .data = {}, .voters = {}};
    if (kind == raft::EntryKind::kConfiguration) {
      if (auto ec = DecodeConfiguration(record.payload, decoded.voters)) {
        return ec;
      }
    } else {
      decoded.data = std::move(record.payload);
    }

    entry = std::move(decoded);
    return {};
  }

  std::error_code Validate(raft::LogEntryView entry) const override {
    LogRecord record;
    std::string configuration;
    return EncodeRecord(entry, max_bytes_, configuration, record);
  }

  std::error_code ReplaceSuffix(uint64_t keep_through, std::span<const raft::LogEntryView> entries) override {
    if (keep_through > kMaxIndex) {
      return std::make_error_code(std::errc::result_out_of_range);
    }

    std::vector<std::string> configurations;
    std::vector<LogRecord> records;
    records.reserve(entries.size());
    for (std::size_t i = 0; i < entries.size(); ++i) {
      const auto& entry = entries[i];
      LogRecord record;
      std::string unused;
      if (entry.kind == raft::EntryKind::kConfiguration && configurations.empty()) {
        configurations.resize(entries.size());
      }

      auto& configuration = entry.kind == raft::EntryKind::kConfiguration ? configurations[i] : unused;
      if (auto ec = EncodeRecord(entry, max_bytes_, configuration, record)) {
        return ec;
      }

      records.push_back(record);
    }

    return log_->ReplaceSuffix(static_cast<int64_t>(keep_through), records);
  }

  std::error_code CompactPrefix(uint64_t first_index) override {
    if (first_index > kMaxIndex) {
      return std::make_error_code(std::errc::result_out_of_range);
    }

    return log_->CompactPrefix(static_cast<int64_t>(first_index));
  }

 private:
  std::unique_ptr<SegmentLog> log_;
  std::size_t max_bytes_;
};

class LocalHardState final : public HardStateStorage {
 public:
  LocalHardState(std::filesystem::path flat, std::unique_ptr<MergedHardState> merged)
      : flat_(std::move(flat)), merged_(std::move(merged)) {}

  std::error_code Load(HardState& state) const override {
    return merged_ ? merged_->Load(state) : LoadHardState(flat_, state);
  }

  std::error_code Save(const HardState& state) override {
    if (!flat_.empty()) {
      if (auto ec = SaveHardState(flat_, state)) {
        return ec;
      }
    }

    return merged_ ? merged_->Save(state) : std::error_code{};
  }

 private:
  std::filesystem::path flat_;
  std::unique_ptr<MergedHardState> merged_;
};

class ReplicaStorage final : public raft::Storage {
 public:
  ReplicaStorage(std::unique_ptr<raft::LogStorage> log, std::unique_ptr<HardStateStorage> hard_state)
      : log_(std::move(log)), hard_state_(std::move(hard_state)) {}

  std::error_code LoadTermVote(raft::TermVote& state) const override {
    HardState decoded;
    if (auto ec = hard_state_->Load(decoded)) {
      return ec;
    }

    if (decoded.term < 0) {
      return Corruption();
    }

    state = {.term = static_cast<uint64_t>(decoded.term), .voted_for = std::move(decoded.voted_for)};
    return {};
  }

  std::error_code SaveTermVote(const raft::TermVote& state) override {
    if (state.term > kMaxIndex) {
      return std::make_error_code(std::errc::value_too_large);
    }

    return hard_state_->Save({.term = static_cast<int64_t>(state.term), .voted_for = state.voted_for});
  }

  uint64_t FirstIndex() const override { return log_->FirstIndex(); }
  uint64_t LastIndex() const override { return log_->LastIndex(); }
  std::optional<uint64_t> BytesThrough(uint64_t index) const override { return log_->BytesThrough(index); }
  std::optional<uint64_t> Term(uint64_t index) const override { return log_->Term(index); }
  std::optional<raft::EntryKind> Kind(uint64_t index) const override { return log_->Kind(index); }
  std::error_code Read(uint64_t index, raft::LogEntry& entry) const override { return log_->Read(index, entry); }
  std::error_code Validate(raft::LogEntryView entry) const override { return log_->Validate(entry); }

  std::error_code ReplaceSuffix(uint64_t keep_through, std::span<const raft::LogEntryView> entries) override {
    return log_->ReplaceSuffix(keep_through, entries);
  }

  std::error_code CompactPrefix(uint64_t first_index) override { return log_->CompactPrefix(first_index); }

 private:
  std::unique_ptr<raft::LogStorage> log_;
  std::unique_ptr<HardStateStorage> hard_state_;
};

}  // namespace

std::error_code LockDirectory(const std::filesystem::path& path, std::vector<File>& locks) {
  File directory(open(path.c_str(), kDirectory));
  if (directory.Get() < 0 || directory.Lock(LOCK_EX | LOCK_NB) != 0) {
    return SysError();
  }

  locks.push_back(std::move(directory));
  return {};
}

std::error_code CheckFlatMetadata(const std::filesystem::path& directory) {
  for (const auto* name : {"CURRENT", "LOCK"}) {
    std::error_code ec;
    const auto status = std::filesystem::symlink_status(directory / name, ec);
    if (status.type() != std::filesystem::file_type::not_found) {
      return ec ? ec : std::make_error_code(std::errc::invalid_argument);
    }
  }

  return {};
}

namespace {

std::error_code PrepareRoot(const FollowerOptions& options, const StorageDirectories& paths, std::vector<File>& locks) {
  const auto& root = options.data_directory;
  std::error_code ec;
  std::filesystem::create_directories(root, ec);
  if (ec) {
    return ec;
  }

  if (auto error = LockDirectory(root, locks)) {
    return error;
  }

  if (!options.storage_directories) {
    for (const auto* path : {&paths.log, &paths.raft_meta, &paths.snapshot}) {
      std::filesystem::create_directory(*path, ec);
      if (ec) {
        return ec;
      }
    }
  }

  if (auto error = SyncDirectory(locks.back().Get())) {
    return error;
  }

  const auto parent_path = root.parent_path();
  const File parent(open(parent_path.empty() ? "." : parent_path.c_str(), kDirectory));
  if (parent.Get() < 0) {
    return SysError();
  }

  return SyncDirectory(parent.Get());
}

std::error_code InitializeSharedMetadata(const std::filesystem::path& flat, MergedHardState& merged) {
  // The braft factories initialize missing pairs at term one. Leave
  // existing pairs alone, including a zero term that bootstrap must see.
  const HardState initial{.term = 1, .voted_for = std::nullopt};
  std::optional<HardState> state;
  if (!flat.empty()) {
    if (auto ec = ReadHardStateFile(flat, state)) {
      return ec;
    }

    if (!state) {
      if (auto ec = SaveHardState(flat, initial)) {
        return ec;
      }
    }
  }

  if (auto ec = merged.Read(state)) {
    return ec;
  }

  return state ? std::error_code{} : merged.Save(initial);
}

std::error_code ReconcileMetadata(const std::filesystem::path& directory, MergedHardState& merged) {
  std::optional<HardState> flat;
  if (auto ec = ReadHardStateFile(directory, flat)) {
    return ec;
  }

  HardState row;
  if (auto ec = merged.Load(row)) {
    return ec;
  }

  if (!flat) {
    return row.term != 0 ? SaveHardState(directory, row) : std::error_code{};
  }

  if (flat->term == row.term) {
    if (flat->voted_for == row.voted_for) {
      return {};
    }

    if (flat->voted_for && row.voted_for) {
      return std::make_error_code(std::errc::state_not_recoverable);
    }
  }

  if (flat->term > row.term || (flat->term == row.term && flat->voted_for)) {
    return merged.Save(*flat);
  }

  return SaveHardState(directory, row);
}

}  // namespace

StorageDirectories StoragePaths(const FollowerOptions& options) {
  if (options.storage_directories) {
    return *options.storage_directories;
  }

  const auto& root = options.data_directory;
  return {.log = root / "log", .raft_meta = root / "raft_meta", .snapshot = root / "snapshot"};
}

std::error_code CheckStoragePaths(const StorageDirectories& paths, MissingDirectory missing, ExternalStorage external) {
  const std::array directories{&paths.log, &paths.raft_meta, &paths.snapshot, &paths.merged_raft_meta};
  std::array<std::filesystem::path, directories.size()> canonical;
  std::array<bool, directories.size()> present{};
  for (std::size_t i = 0; i < directories.size(); ++i) {
    const auto& path = *directories[i];
    if (path.empty() && (&path == &paths.snapshot || &path == &paths.merged_raft_meta ||
                         (&path == &paths.log && external.log) || (&path == &paths.raft_meta && external.hard_state))) {
      continue;
    }

    if (!path.has_filename() || path.filename() == "." || path.filename() == "..") {
      return std::make_error_code(std::errc::invalid_argument);
    }

    std::error_code ec;
    const auto status = std::filesystem::symlink_status(path, ec);
    const bool allow_missing = missing == MissingDirectory::kAllow ||
                               (missing == MissingDirectory::kAllowSnapshot && &path == &paths.snapshot);
    const bool absent = allow_missing && status.type() == std::filesystem::file_type::not_found;
    if (ec && !absent) {
      return ec;
    }

    if (!absent && !std::filesystem::is_directory(status)) {
      return std::make_error_code(std::errc::not_a_directory);
    }

    present[i] = !absent;
    if (absent) {
      const auto absolute = std::filesystem::absolute(path, ec);
      if (ec) {
        return ec;
      }

      canonical[i] = std::filesystem::weakly_canonical(absolute, ec);
    } else {
      canonical[i] = std::filesystem::canonical(path, ec);
    }

    if (ec) {
      return ec;
    }
  }

  // Snapshot cleanup can remove a whole subtree. Compare directory identity
  // so alternate spellings on a case-insensitive filesystem cannot hide it.
  for (std::size_t i = 0; i < canonical.size(); ++i) {
    const auto& path = canonical[i];
    for (const auto& other : canonical) {
      if (&path == &other || path.empty() || other.empty()) {
        continue;
      }

      for (auto ancestor = other;; ancestor = ancestor.parent_path()) {
        std::error_code ec;
        const bool compare_identity =
            present[i] && (missing == MissingDirectory::kReject || std::filesystem::exists(ancestor, ec));
        if (path == ancestor || (compare_identity && std::filesystem::equivalent(path, ancestor, ec))) {
          return std::make_error_code(std::errc::invalid_argument);
        }

        if (ec) {
          return ec;
        }

        if (!ancestor.has_relative_path()) {
          break;
        }
      }
    }
  }

  return {};
}

std::error_code CheckReplicaStoragePaths(const FollowerOptions& options, const StorageDirectories& paths,
                                         MissingDirectory missing) {
  if (options.open_log && (!options.storage_directories || !paths.log.empty())) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  if (options.open_hard_state && (!options.storage_directories || !paths.raft_meta.empty() ||
                                  !paths.merged_raft_meta.empty() || options.merged_meta_key)) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  return options.storage_directories
             ? CheckStoragePaths(paths, missing,
                                 {.log = bool(options.open_log), .hard_state = bool(options.open_hard_state)})
             : std::error_code{};
}

std::error_code PrepareStorage(const FollowerOptions& options, const StorageDirectories& paths,
                               std::vector<File>& locks, bool create_snapshot) {
  const auto missing = create_snapshot ? MissingDirectory::kAllowSnapshot : MissingDirectory::kReject;
  if (auto ec = CheckReplicaStoragePaths(options, paths, missing)) {
    return ec;
  }

  if (!options.storage_directories && options.data_directory.empty()) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  if (!options.data_directory.empty()) {
    if (auto ec = PrepareRoot(options, paths, locks)) {
      return ec;
    }
  }

  if (!options.open_hard_state && (!options.merged_meta_key || !paths.merged_raft_meta.empty())) {
    if (auto ec = LockDirectory(paths.raft_meta, locks)) {
      return ec;
    }
  }

  if (paths.snapshot.empty()) {
    return {};
  }

  if (create_snapshot && options.storage_directories) {
    std::error_code ec;
    std::filesystem::create_directory(paths.snapshot, ec);
    if (ec) {
      return ec;
    }
  }

  // The log and merged metadata acquire their locks when opened.
  return LockDirectory(paths.snapshot, locks);
}

std::error_code InspectPeer(const FollowerOptions& options, std::vector<File>& locks, uint64_t& term, uint64_t& last) {
  const auto paths = StoragePaths(options);
  if (auto ec = CheckFlatMetadata(paths.raft_meta)) {
    return ec;
  }

  // A missing vote file must not turn an old voter into a new one.
  std::optional<HardState> saved;
  if (auto ec = ReadHardStateFile(paths.raft_meta, saved)) {
    return ec;
  }
  if (!saved) {
    return Corruption();
  }

  if (auto ec = LockDirectory(paths.log, locks)) {
    return ec;
  }
  if (auto ec = InspectLog(paths.log, locks.back().Get(), options.log_options.max_entry_bytes, last)) {
    return ec;
  }

  term = static_cast<uint64_t>(saved->term);
  return {};
}

std::unique_ptr<raft::Storage> OpenStorage(const StorageDirectories& paths, const FollowerOptions& options,
                                           std::error_code& ec, SharedMetadataStart start) {
  const bool mixed = !paths.merged_raft_meta.empty();
  if (mixed && !options.merged_meta_key) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return {};
  }

  std::filesystem::path flat;
  if (!options.open_hard_state && (mixed || !options.merged_meta_key)) {
    flat = paths.raft_meta;
    if ((ec = CheckFlatMetadata(flat))) {
      return {};
    }

    // The vote file is synced before rename. Reopen must also sync the
    // name before a repeated vote can use it without writing again.
    File metadata(open(flat.c_str(), kDirectory));
    ec = metadata.Get() < 0 ? SysError() : SyncDirectory(metadata.Get());
    if (ec) {
      return {};
    }
  }

  std::unique_ptr<MergedHardState> merged;
  if (options.merged_meta_key) {
    merged = OpenMergedHardState(mixed ? paths.merged_raft_meta : paths.raft_meta, *options.merged_meta_key, ec);
    if (!merged) {
      return {};
    }
  }

  std::unique_ptr<raft::LogStorage> log;
  if (options.open_log) {
    log = options.open_log(ec);
  } else if (auto segments = SegmentLog::Open(paths.log, options.log_options, ec)) {
    log = std::make_unique<SegmentStorage>(std::move(segments), options.log_options.max_entry_bytes);
  }

  if (ec || !log) {
    if (!ec) {
      ec = std::make_error_code(std::errc::io_error);
    }
    return {};
  }

  if (merged && start == SharedMetadataStart::kBootstrap) {
    if (log->FirstIndex() != 1 || log->LastIndex() != 0) {
      ec = std::make_error_code(std::errc::directory_not_empty);
      return {};
    }

    if ((ec = InitializeSharedMetadata(flat, *merged))) {
      return {};
    }
  }

  if (mixed && (ec = ReconcileMetadata(flat, *merged))) {
    return {};
  }

  auto hard_state = options.open_hard_state ? options.open_hard_state(ec)
                                            : std::make_unique<LocalHardState>(std::move(flat), std::move(merged));
  if (ec || !hard_state) {
    if (!ec) {
      ec = std::make_error_code(std::errc::io_error);
    }

    return {};
  }

  return std::make_unique<ReplicaStorage>(std::move(log), std::move(hard_state));
}

std::error_code ToStoredRecord(raft::LogEntry entry, StoredLogRecord& record) {
  if (entry.kind == raft::EntryKind::kConfiguration) {
    if (auto ec = detail::EncodeConfiguration(entry.voters.peers, entry.voters.old_peers,
                                              std::numeric_limits<int32_t>::max(), entry.data)) {
      return ec;
    }
  }

  record = {.term = static_cast<int64_t>(entry.term),
            .type = detail::ToEntryType(entry.kind),
            .payload = std::move(entry.data)};
  return {};
}

}  // namespace quorumkit::braft::detail
