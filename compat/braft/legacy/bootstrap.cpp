#include <braft/raft.h>

#include <limits>
#include <memory>
#include <utility>

#include "../configuration_record.hpp"
#include "../peer_lists.hpp"
#include "../segment_storage.hpp"
#include "local_path.hpp"
#include "log_flags.hpp"
#include "quorumkit/braft/hard_state.hpp"

#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
#include "snapshot.hpp"
#endif

namespace braft {
namespace {

namespace compat = quorumkit::braft;

std::error_code WriteBootstrap(compat::SegmentLog& log, const compat::StorageDirectories& paths,
                               const BootstrapOptions& options, std::vector<std::string> peers,
                               std::string_view configuration) {
  std::unique_ptr<compat::StagedSnapshot> stage;
#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
  if (options.last_log_index != 0) {
    std::error_code error;
    stage = compat::StagedSnapshot::CaptureLocal(
        paths.snapshot,
        {.index = options.last_log_index, .term = 1, .peers = std::move(peers), .old_peers = {}, .files = {}},
        [&](const auto& directory, auto& files) {
          return compat::legacy::SaveSnapshot(*options.fsm, directory, files);
        },
        error);
    if (!stage) {
      return error;
    }
  }
#else
  (void)peers;
#endif

  if (auto error = compat::SaveHardState(paths.raft_meta, {.term = 1, .voted_for = {}})) {
    return error;
  }

  if (stage) {
    if (auto error = stage->Publish()) {
      return error;
    }

    if (auto error = log.CompactPrefix(options.last_log_index + 1)) {
      return error;
    }
  }

  const compat::LogRecord record{.term = 1, .type = compat::EntryType::kConfiguration, .payload = configuration};
  return log.ReplaceSuffix(options.last_log_index, std::span{&record, 1});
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
  auto metadata = compat::legacy::LocalPath(options.raft_meta_uri);
  auto snapshot = options.snapshot_uri.empty() ? std::optional{std::filesystem::path{}}
                                               : compat::legacy::LocalPath(options.snapshot_uri);
  if (!log_path || !metadata || !snapshot) {
    return -1;
  }

  std::vector<std::string> peers;
  peers.reserve(options.group_conf.size());
  for (const auto& peer : options.group_conf) {
    peers.push_back(peer.to_string());
  }

  const compat::SegmentLog::Options log_options{.segment_bytes = static_cast<std::size_t>(segment_bytes),
                                                .require_empty = true};
  std::string configuration;
  if (!compat::detail::ValidPeers(peers) ||
      compat::detail::EncodeConfiguration(peers, {}, log_options.max_entry_bytes, configuration)) {
    return -1;
  }

  compat::FollowerOptions storage{
      .data_directory = compat::legacy::StandardStorageRoot(*log_path, *metadata, *snapshot),
      .group_id = {},
      .local_peer = {},
      .snapshot_voters = {}};
  if (storage.data_directory.empty()) {
    storage.storage_directories = compat::StorageDirectories{
        .log = std::move(*log_path), .raft_meta = std::move(*metadata), .snapshot = std::move(*snapshot)};
  }

  const auto paths = compat::detail::StoragePaths(storage);
  std::vector<compat::detail::File> locks;
  if (compat::detail::PrepareStorage(storage, paths, locks) || compat::detail::CheckStoragePaths(paths)) {
    return -1;
  }

  std::error_code error;
  if (!std::filesystem::is_empty(paths.raft_meta, error) ||
      (!paths.snapshot.empty() && !std::filesystem::is_empty(paths.snapshot, error))) {
    return -1;
  }

  auto log = compat::SegmentLog::Open(paths.log, log_options, error);
  if (!log) {
    return -1;
  }

  error = WriteBootstrap(*log, paths, options, std::move(peers), configuration);
  if (options.fsm) {
    options.fsm->on_shutdown();
  }

  return error ? -1 : 0;
}

}  // namespace braft
