#include <braft/raft.h>
#include <braft/storage.h>

#include <cerrno>
#include <limits>
#include <memory>
#include <utility>

#include "../configuration_record.hpp"
#include "../peer_lists.hpp"
#include "../storage/segment_storage.hpp"
#include "local_path.hpp"
#include "log_flags.hpp"
#include "meta_storage.hpp"
#include "metadata_paths.hpp"
#include "storage_uri.hpp"

#ifdef QUORUMKIT_BRAFT_LOG_ENTRIES
#include "log_storage.hpp"
#endif

#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
#include "snapshot.hpp"
#endif

namespace braft {
namespace {

namespace compat = quorumkit::braft;

std::error_code WriteBootstrap(quorumkit::raft::Storage& storage, const compat::StorageDirectories& paths,
                               const BootstrapOptions& options, const std::vector<std::string>& peers,
                               std::optional<uint64_t> existing_term, SnapshotStorage* registered) {
  const auto term = existing_term.value_or(1);
  const quorumkit::raft::LogEntryView record{
      .term = term, .kind = quorumkit::raft::EntryKind::kConfiguration, .voters = peers};
  if (auto error = storage.Validate(record)) {
    return error;
  }

  const auto index = static_cast<uint64_t>(options.last_log_index);
  const auto save_term = [&] {
    return existing_term ? std::error_code{} : storage.SaveTermVote({.term = term, .voted_for = {}});
  };
  if (index == 0) {
    if (auto error = save_term()) {
      return error;
    }

    return storage.ReplaceSuffix(index, std::span{&record, 1});
  }

#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
  const compat::SnapshotManifest manifest{
      .index = options.last_log_index, .term = 1, .peers = peers, .old_peers = {}, .files = {}};
  if (registered) {
    auto* writer = registered->create();
    if (!writer) {
      return std::make_error_code(std::errc::io_error);
    }

    auto error = compat::legacy::SaveSnapshot(*options.fsm, *writer, manifest);
    if (!error) {
      error = save_term();
    }

    if (error) {
      writer->set_error(error.value(), "%s", error.message().c_str());
    }

    const int closed = registered->close(writer);
    if (error || closed != 0) {
      return error ? error : std::make_error_code(std::errc::io_error);
    }
  } else {
    std::error_code error;
    auto stage = compat::StagedSnapshot::CaptureLocal(
        paths.snapshot, manifest,
        [&](const auto& directory, auto& files) {
          return compat::legacy::SaveSnapshot(*options.fsm, directory, files);
        },
        error);
    if (!stage) {
      return error;
    }

    if (auto publish = save_term(); publish || (publish = stage->Publish())) {
      return publish;
    }
  }

  if (auto error = storage.CompactPrefix(index + 1)) {
    return error;
  }
#else
  (void)paths;
  (void)registered;
  return std::make_error_code(std::errc::operation_not_supported);
#endif

  return storage.ReplaceSuffix(index, std::span{&record, 1});
}

}  // namespace

BootstrapOptions::BootstrapOptions()
    : last_log_index(0), fsm(nullptr), node_owns_fsm(false), usercode_in_pthread(false) {}

int bootstrap(const BootstrapOptions& options) {
  const auto segment_bytes = FLAGS_raft_max_segment_size;
  if (segment_bytes <= 0 || options.group_conf.empty() || options.last_log_index < 0 ||
      options.last_log_index >= std::numeric_limits<int64_t>::max() - 1 ||
      (options.last_log_index != 0 && (!options.fsm || options.snapshot_uri.empty()))) {
    return -1;
  }

#ifndef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
  if (options.last_log_index != 0) {
    return -1;
  }
#endif

  std::unique_ptr<StateMachine> owned(options.node_owns_fsm ? options.fsm : nullptr);
  auto log_path = compat::legacy::LocalPath(options.log_uri);
#ifdef QUORUMKIT_BRAFT_LOG_ENTRIES
  auto log_extension = log_path ? std::nullopt : compat::legacy::FindLogStorageExtension(options.log_uri);
  if (log_extension) {
    log_path.emplace();
  }
#endif

  auto metadata = compat::legacy::ParseMetaPaths(options.raft_meta_uri);
  auto meta_extension = metadata ? std::nullopt : compat::legacy::FindMetaStorageExtension(options.raft_meta_uri);
  if (meta_extension) {
    metadata.emplace();
  }

  auto snapshot = options.snapshot_uri.empty() ? std::optional{std::filesystem::path{}}
                                               : compat::legacy::LocalPath(options.snapshot_uri);
  const auto snapshot_extension =
      snapshot ? std::nullopt
               : compat::legacy::FindStorageExtension(options.snapshot_uri, snapshot_storage_extension(), {"local"});
  if (snapshot_extension) {
    snapshot.emplace();
  }

  if (!log_path || !metadata || !snapshot) {
    return -1;
  }

#ifndef QUORUMKIT_BRAFT_MERGED_META
  if (metadata->uses_leveldb) {
    return -1;
  }
#endif

  std::vector<std::string> peers;
  peers.reserve(options.group_conf.size());
  for (const auto& peer : options.group_conf) {
    peers.push_back(peer.to_string());
  }

  const bool shared_metadata = metadata->uses_leveldb;
  compat::FollowerOptions storage{.data_directory = {}, .group_id = {}, .local_peer = {}, .snapshot_voters = {}};
  if (!shared_metadata && !snapshot_extension) {
    storage.data_directory = compat::legacy::StandardStorageRoot(*log_path, metadata->primary, *snapshot);
  }

  storage.log_options.segment_bytes = static_cast<std::size_t>(segment_bytes);
  storage.log_options.require_empty = true;
  std::string configuration;
  if (!compat::detail::ValidPeers(peers) ||
      compat::detail::EncodeConfiguration(peers, {}, storage.log_options.max_entry_bytes, configuration)) {
    return -1;
  }

#ifdef QUORUMKIT_BRAFT_LOG_ENTRIES
  if (log_extension) {
    storage.open_log = [ext = std::move(*log_extension), max_bytes = storage.log_options.max_entry_bytes](auto& ec) {
      return compat::legacy::OpenLegacyLog(ext, max_bytes, ec);
    };
  }
#endif

  // BootstrapOptions has no group or local peer. Stock braft uses the
  // empty group and the default peer index zero for this row.
  if (meta_extension) {
    storage.open_hard_state = [ext = std::move(*meta_extension)](auto& ec) {
      return compat::legacy::OpenLegacyMeta(ext, "_0", ec);
    };
  } else if (shared_metadata) {
    storage.merged_meta_key = "_0";
  }

  if (storage.data_directory.empty()) {
    storage.storage_directories = compat::StorageDirectories{.log = std::move(*log_path),
                                                             .raft_meta = std::move(metadata->primary),
                                                             .snapshot = std::move(*snapshot),
                                                             .merged_raft_meta = std::move(metadata->mixed_db)};
  }

  const auto paths = compat::detail::StoragePaths(storage);
  std::vector<compat::detail::File> locks;
  if (compat::detail::PrepareStorage(storage, paths, locks) ||
      compat::detail::CheckStoragePaths(paths, compat::detail::MissingDirectory::kReject,
                                        {.log = bool(storage.open_log), .hard_state = bool(storage.open_hard_state)})) {
    return -1;
  }

  std::error_code error;
  if ((!storage.open_hard_state && !shared_metadata && !std::filesystem::is_empty(paths.raft_meta, error)) ||
      (!paths.snapshot.empty() && !std::filesystem::is_empty(paths.snapshot, error))) {
    return -1;
  }

  auto opened = compat::detail::OpenStorage(paths, storage, error, compat::detail::SharedMetadataStart::kBootstrap);
  if (!opened || opened->FirstIndex() != 1 || opened->LastIndex() != 0) {
    return -1;
  }

  std::optional<uint64_t> existing_term;
  if (storage.open_hard_state || shared_metadata) {
    quorumkit::raft::TermVote state;
    if (opened->LoadTermVote(state)) {
      return -1;
    }

    // Stock braft initializes a zero row and returns failure on that
    // call. A later call can use the initialized term to write the log.
    if (state.term == 0) {
      (void)opened->SaveTermVote({.term = 1, .voted_for = {}});
      return -1;
    }

    existing_term = state.term;
  }

  std::unique_ptr<SnapshotStorage> registered;
  if (snapshot_extension && options.last_log_index != 0) {
    registered.reset(snapshot_extension->type->new_instance(snapshot_extension->parameter));
    if (!registered || registered->init() != 0) {
      return -1;
    }

    errno = 0;
    if (auto* reader = registered->open()) {
      (void)registered->close(reader);
      return -1;
    }

    if (errno != 0 && errno != ENOENT && errno != ENODATA) {
      return -1;
    }
  }

  error = WriteBootstrap(*opened, paths, options, peers, existing_term, registered.get());
  if (options.fsm) {
    options.fsm->on_shutdown();
  }

  return error ? -1 : 0;
}

}  // namespace braft
