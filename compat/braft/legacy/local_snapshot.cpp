#include "local_snapshot.hpp"

#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
#include <braft/snapshot.h>
#endif
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
#include <braft/file_system_adaptor.h>
#endif
#include <brpc/channel.h>
#include <fcntl.h>
#include <unistd.h>

#include <cerrno>
#include <chrono>
#include <optional>
#include <thread>
#include <utility>

#include "../peer_endpoint.hpp"
#include "../snapshot_client.hpp"
#include "../snapshot_directories.hpp"
#include "../snapshot_payload.hpp"
#include "../storage/segment_storage.hpp"
#include "local_path.hpp"
#include "log_flags.hpp"

namespace quorumkit::braft::legacy {

namespace {

namespace fs = std::filesystem;

constexpr int kDirectory = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;

std::error_code CheckSnapshotPath(const fs::path& path, detail::MissingDirectory missing) {
  return detail::CheckStoragePaths({.snapshot = path}, missing, {.log = true, .hard_state = true});
}

detail::File OpenParent(const fs::path& path) {
  return detail::File(
      open(path.has_parent_path() ? path.parent_path().c_str() : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
}

}  // namespace

int LocalSnapshots::Init(ReaderFactory factory) {
  std::scoped_lock lock(mutex_);
  if (!locks_.empty()) {
    return failed_ ? EIO : 0;
  }

  auto ec = CheckSnapshotPath(path_, detail::MissingDirectory::kAllow);
  if (ec) {
    return ec.value();
  }

  if (::braft::FLAGS_raft_create_parent_directories) {
    fs::create_directories(path_, ec);
  } else {
    fs::create_directory(path_, ec);
  }

  std::vector<detail::File> locks;
  if (ec || (ec = detail::LockDirectory(path_, locks)) || (ec = detail::CheckFlatMetadata(path_))) {
    return ec.value();
  }

  auto parent = OpenParent(path_);
  if (parent.Get() < 0) {
    return errno;
  }

  if ((ec = detail::SyncDirectory(locks.back().Get())) || (ec = detail::SyncDirectory(parent.Get())) ||
      (ec = detail::RemoveAbandonedSnapshots(path_)) || (ec = PruneOld())) {
    return ec.value();
  }

  reader_factory_ = factory;
  locks_ = std::move(locks);
  return 0;
}

std::unique_ptr<Writer> LocalSnapshots::CreateWriter() {
  std::scoped_lock lock(mutex_);
  if (const int error = Ready()) {
    errno = error;
    return nullptr;
  }

  std::error_code ec;
  auto stage = StagedSnapshot::BeginLocal(path_, ec);
  if (!stage) {
    errno = ec.value();
    return nullptr;
  }

  return std::make_unique<Writer>(this, std::move(stage));
}

int LocalSnapshots::close(::braft::SnapshotWriter* writer) {
  auto* local = dynamic_cast<Writer*>(writer);
  if (!local || local->Owner() != this) {
    return EINVAL;
  }

  const std::unique_ptr<Writer> closing(local);
  return CloseWriter(*closing);
}

int LocalSnapshots::CloseWriter(Writer& writer) {
  std::scoped_lock lock(mutex_);
  if (const int error = Ready()) {
    return error;
  }

  if (!writer.ok()) {
    return writer.error_code();
  }

  if (auto ec = writer.Seal()) {
    return ec.value();
  }

  return Publish(writer.Stage()).value();
}

::braft::SnapshotReader* LocalSnapshots::OpenAt(butil::EndPoint address) {
  std::scoped_lock lock(mutex_);
  if (const int error = Ready()) {
    errno = error;
    return nullptr;
  }

  return WrapReader(OpenLatest(address));
}

int LocalSnapshots::close(::braft::SnapshotReader* reader) {
  std::scoped_lock lock(mutex_);
  if (ReaderOwner(reader) != this) {
    return EINVAL;
  }

  delete reader;
  return failed_ ? 0 : PruneOld().value();
}

int LocalSnapshots::set_filter_before_copy_remote() {
  std::scoped_lock lock(mutex_);
  reuse_files_ = true;
  return 0;
}

int LocalSnapshots::set_snapshot_throttle(::braft::SnapshotThrottle* throttle) {
  std::scoped_lock lock(mutex_);
  throttle_ = throttle;
  return 0;
}

int LocalSnapshots::set_file_system_adaptor(::braft::FileSystemAdaptor* fs) {
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
  if (fs == ::braft::default_file_system()) {
    return 0;
  }
#else
  (void)fs;
#endif
  return EOPNOTSUPP;
}

::braft::SnapshotStorage* LocalSnapshots::new_instance(const std::string& path) const {
  const auto local = LocalPath(path, "");
  return local ? CreateLocalSnapshotStorage(*local) : nullptr;
}

butil::Status LocalSnapshots::gc_instance(const std::string& path) const {
  const auto local = LocalPath(path, "");
  return local ? DestroyLocalSnapshotStorage(*local) : butil::Status{EINVAL, "Invalid snapshot path"};
}

::braft::SnapshotReader* LocalSnapshots::WrapReader(std::unique_ptr<Reader> reader) const {
  return reader && reader_factory_ ? reader_factory_(std::move(reader)) : reader.release();
}

std::unique_ptr<Reader> LocalSnapshots::OpenLatest(butil::EndPoint address) {
  std::optional<PublishedSnapshot> snapshot;
  if (auto ec = detail::LoadRestorableSnapshot(path_, snapshot)) {
    errno = ec.value();
    return nullptr;
  }

  if (!snapshot) {
    errno = ENODATA;
    return nullptr;
  }

  // Pruning needs an exclusive lock. Keep this shared lock in the reader
  // so it can still open files after a newer snapshot arrives.
  detail::File directory(::open(snapshot->directory.c_str(), kDirectory));
  if (directory.Get() < 0 || directory.Lock(LOCK_SH | LOCK_NB) != 0) {
    return nullptr;
  }

  return std::make_unique<Reader>(this, std::move(*snapshot), std::move(directory), address,
                                  MakeSnapshotRateLimit(throttle_));
}

std::error_code LocalSnapshots::Publish(StagedSnapshot& stage) {
  std::optional<PublishedSnapshot> latest;
  if (auto ec = LoadLatestSnapshot(path_, latest)) {
    return ec;
  }

  if (latest) {
    const auto index = stage.Manifest().index;
    if (latest->manifest.index > index) {
      return {ESTALE, std::generic_category()};
    }

    if (latest->manifest.index == index) {
      return std::make_error_code(std::errc::file_exists);
    }
  }

  if (auto ec = stage.Publish()) {
    // The next owner must sync the published name before it can be used.
    failed_ = stage.Publication() != SnapshotPublication::kUnchanged;
    return ec;
  }

  auto ec = PruneSnapshots(path_, stage.Manifest().index);
  failed_ = bool(ec);
  return ec;
}

std::error_code LocalSnapshots::FinishCopy(StagedSnapshot& stage, std::stop_token stop, butil::EndPoint address,
                                           ::braft::SnapshotReader*& reader) {
  std::scoped_lock lock(mutex_);
  if (stop.stop_requested()) {
    return std::make_error_code(std::errc::operation_canceled);
  }

  if (const int error = Ready()) {
    return {error, std::generic_category()};
  }

  auto ec = Publish(stage);
  if (ec && ec != std::errc::file_exists) {
    return ec;
  }

  auto latest = OpenLatest(address);
  if (!latest) {
    return detail::SysError();
  }

  // A repeat copy can open the same snapshot. It must not replace
  // a snapshot with a different term, index, or voter set.
  if (!SameSnapshotMetadata(latest->Manifest(), stage.Manifest())) {
    return std::make_error_code(std::errc::file_exists);
  }

  reader = WrapReader(std::move(latest));
  return {};
}

int LocalSnapshots::Ready() const {
  if (failed_) {
    return EIO;
  }

  return locks_.empty() ? EINVAL : 0;
}

std::error_code LocalSnapshots::PruneOld() {
  std::optional<PublishedSnapshot> latest;
  if (auto ec = detail::LoadRestorableSnapshot(path_, latest)) {
    return ec;
  }

  return latest ? PruneSnapshots(path_, latest->manifest.index) : std::error_code{};
}

class LocalSnapshots::Copier final : public ::braft::SnapshotCopier {
 public:
  Copier(LocalSnapshots& storage, butil::EndPoint address) : storage_(storage), address_(address) {}
  ~Copier() override {
    cancel();
    join();
    if (reader_ && !claimed_) {
      (void)storage_.close(reader_);
    }
  }

  std::error_code Start(const RemoteSnapshotReader& source, SnapshotDownloadOptions download) {
    butil::EndPoint endpoint;
    if (detail::EndpointPrefix(source.address) != source.address ||
        butil::str2endpoint(source.address.c_str(), &endpoint) != 0 || endpoint.port <= 0) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    brpc::ChannelOptions options;
    options.protocol = "baidu_std";
    options.timeout_ms = static_cast<int>(kTimeout.count());
    options.connect_timeout_ms = 1000;
    options.max_retry = 0;
    if (channel_.Init(endpoint, &options) != 0) {
      return std::make_error_code(std::errc::invalid_argument);
    }

    try {
      worker_ = std::thread([this, id = source.reader_id, download = std::move(download)] { Copy(id, download); });
    } catch (const std::system_error& error) {
      return error.code();
    }

    return {};
  }

  void cancel() override { stop_.request_stop(); }

  void join() override {
    std::scoped_lock lock(join_mutex_);
    if (worker_.joinable()) {
      worker_.join();
    }
  }

  ::braft::SnapshotReader* get_reader() override {
    join();
    std::scoped_lock lock(join_mutex_);
    claimed_ = true;
    return reader_;
  }

  LocalSnapshots& Storage() const { return storage_; }

 private:
  static constexpr auto kTimeout = std::chrono::milliseconds(10000);

  void Copy(int64_t id, const SnapshotDownloadOptions& download) {
    const auto stop = stop_.get_token();
    const auto fetch = [&](const RpcPacket& request, RpcPacket& response) {
      return detail::CallRpc(channel_, RpcMethod::kGetFile, request, response, stop);
    };
    const auto retry = [&](auto elapsed) {
      const auto& limit = download.rate_limit;
      const auto delay = limit && limit->retry_delay ? limit->retry_delay() : std::chrono::milliseconds(100);
      return detail::WaitForSnapshotRetry(elapsed, kTimeout, delay, stop);
    };

    std::error_code ec;
    auto stage = StagedSnapshot::Download(storage_.path_, id, download, fetch, ec, retry);
    if (stage) {
      ec = storage_.FinishCopy(*stage, stop, address_, reader_);
    }

    if (ec) {
      set_error(ec.value(), "%s", ec.message().c_str());
    }
  }

  LocalSnapshots& storage_;
  butil::EndPoint address_;
  brpc::Channel channel_;
  std::stop_source stop_;
  std::thread worker_;
  std::mutex join_mutex_;
  ::braft::SnapshotReader* reader_ = nullptr;
  bool claimed_ = false;
};

::braft::SnapshotReader* WaitForCopy(::braft::SnapshotStorage& store, ::braft::SnapshotCopier* copier) {
  if (!copier) {
    return nullptr;
  }

  copier->join();
  auto* reader = copier->get_reader();
  const auto error = copier->error_code();
  store.close(copier);
  if (!reader) {
    errno = error;
  }

  return reader;
}

::braft::SnapshotReader* LocalSnapshots::copy_from(const std::string& uri) {
  return WaitForCopy(*this, start_to_copy_from(uri));
}

::braft::SnapshotCopier* LocalSnapshots::StartCopy(const std::string& uri, butil::EndPoint address) {
  SnapshotDownloadOptions options;
  {
    std::scoped_lock lock(mutex_);
    if (const int error = Ready()) {
      errno = error;
      return nullptr;
    }

    options.reuse_local_files = reuse_files_;
    options.rate_limit = MakeSnapshotRateLimit(throttle_);
  }

  RemoteSnapshotReader source;
  if (auto ec = ParseSnapshotUri(uri, source)) {
    errno = ec.value();
    return nullptr;
  }

  auto copier = std::make_unique<Copier>(*this, address);
  if (auto ec = copier->Start(source, std::move(options))) {
    errno = ec.value();
    return nullptr;
  }

  return copier.release();
}

int LocalSnapshots::close(::braft::SnapshotCopier* copier) {
  auto* local = dynamic_cast<Copier*>(copier);
  if (!local || &local->Storage() != this) {
    return EINVAL;
  }

  delete local;
  return 0;
}

::braft::SnapshotStorage* CreateLocalSnapshotStorage(const fs::path& path) {
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  return new ::braft::LocalSnapshotStorage(path.string());
#else
  return new LocalSnapshots(path);
#endif
}

butil::Status DestroyLocalSnapshotStorage(const fs::path& path) {
  if (auto ec = CheckSnapshotPath(path, detail::MissingDirectory::kAllow)) {
    return {ec.value(), "Invalid snapshot path"};
  }

  std::error_code ec;
  const bool exists = fs::exists(path, ec);
  if (ec) {
    return {ec.value(), "Cannot find snapshot directory"};
  }

  std::vector<detail::File> locks;
  if (exists) {
    detail::SnapshotDirectories snapshots;
    if ((ec = detail::LockDirectory(path, locks)) || (ec = detail::CheckFlatMetadata(path)) ||
        (ec = detail::ListSnapshots(path, snapshots))) {
      return {ec.value(), "Cannot open snapshot store for removal"};
    }

    for (const auto& [_, snapshot] : snapshots) {
      if ((ec = detail::LockDirectory(snapshot, locks))) {
        return {ec.value(), "Cannot lock snapshot for removal"};
      }
    }
  }

  auto parent = OpenParent(path);
  if (parent.Get() < 0) {
    return !exists && errno == ENOENT ? butil::Status{} : butil::Status{errno, "Cannot open snapshot parent"};
  }

  if (exists) {
    fs::remove_all(path, ec);
    if (ec) {
      return {ec.value(), "Cannot remove snapshot directory"};
    }
  }

  ec = detail::SyncDirectory(parent.Get());
  return ec ? butil::Status{ec.value(), "Cannot sync snapshot removal"} : butil::Status{};
}

}  // namespace quorumkit::braft::legacy
