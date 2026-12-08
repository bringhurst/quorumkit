#include "snapshot.hpp"

#include <braft/local_file_meta.pb.h>
#include <braft/raft.pb.h>
#include <braft/storage.h>
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
#include <braft/snapshot.h>
#endif
#include <brpc/channel.h>
#include <fcntl.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <future>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <stop_token>
#include <thread>
#include <utility>

#include "../peer_endpoint.hpp"
#include "../segment_storage.hpp"
#include "../snapshot_client.hpp"
#include "../snapshot_directories.hpp"
#include "../snapshot_names.hpp"
#include "../snapshot_payload.hpp"
#include "local_path.hpp"
#include "log_flags.hpp"
#include "quorumkit/braft/snapshot_download.hpp"
#include "quorumkit/braft/snapshot_files.hpp"
#include "services.hpp"
#include "snapshot_throttle.hpp"

#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
#include <braft/file_system_adaptor.h>
#endif

namespace quorumkit::braft::legacy {
namespace {

namespace fs = std::filesystem;

constexpr int kDirectory = O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW;

class LocalSnapshots;

void ListFiles(std::span<const SnapshotFile> files, std::vector<std::string>* names) {
  names->clear();
  names->reserve(files.size());
  for (const auto& file : files) {
    names->push_back(file.name);
  }
}

int GetFileMeta(std::span<const SnapshotFile> files, const std::string& name, google::protobuf::Message* result) {
  const auto file = std::ranges::find(files, name, &SnapshotFile::name);
  if (file == files.end()) {
    return -1;
  }

  if (!result) {
    return 0;
  }

  auto* metadata = dynamic_cast<::braft::LocalFileMeta*>(result);
  if (!metadata) {
    return -1;
  }

  metadata->Clear();
  if (file->user_meta) {
    metadata->set_user_meta(*file->user_meta);
  }

  if (file->source) {
    metadata->set_source(*file->source == FileSource::kLocal ? ::braft::FILE_SOURCE_LOCAL
                                                             : ::braft::FILE_SOURCE_REFERENCE);
  }

  if (file->checksum) {
    metadata->set_checksum(*file->checksum);
  }

  return 0;
}

class Writer final : public ::braft::SnapshotWriter {
 public:
  explicit Writer(const fs::path& directory) : directory_(directory.string()) {}
  Writer(LocalSnapshots* owner, std::unique_ptr<StagedSnapshot> stage)
      : directory_(stage->Directory().string()), owner_(owner), stage_(std::move(stage)) {}

  std::string get_path() override { return directory_; }
  void list_files(std::vector<std::string>* names) override { ListFiles(manifest_.files, names); }
  int get_file_meta(const std::string& name, google::protobuf::Message* result) override {
    return GetFileMeta(manifest_.files, name, result);
  }

  int save_meta(const ::braft::SnapshotMeta& meta) override {
    if (!stage_ || !meta.IsInitialized()) {
      return -1;
    }

    manifest_.index = meta.last_included_index();
    manifest_.term = meta.last_included_term();
    manifest_.peers.assign(meta.peers().begin(), meta.peers().end());
    manifest_.old_peers.assign(meta.old_peers().begin(), meta.old_peers().end());
    return 0;
  }

  int add_file(const std::string& name, const google::protobuf::Message* metadata) override {
    if (!detail::ValidSnapshotPayloadName(name) || GetFileMeta(manifest_.files, name, nullptr) == 0) {
      return -1;
    }

    SnapshotFile file{.name = name, .user_meta = {}, .source = {}, .checksum = {}};
    if (metadata) {
      const auto* local = dynamic_cast<const ::braft::LocalFileMeta*>(metadata);
      if (!local || (local->has_source() && local->source() != ::braft::FILE_SOURCE_LOCAL)) {
        return -1;
      }

      if (local->has_user_meta()) {
        file.user_meta = local->user_meta();
      }

      if (local->has_source()) {
        file.source = FileSource::kLocal;
      }

      if (local->has_checksum()) {
        file.checksum = local->checksum();
      }
    }

    manifest_.files.push_back(std::move(file));
    return 0;
  }

  int remove_file(const std::string& name) override {
    return std::erase_if(manifest_.files, [&](const auto& file) { return file.name == name; }) == 1 ? 0 : -1;
  }

  std::vector<SnapshotFile> TakeFiles() { return std::move(manifest_.files); }
  LocalSnapshots* Owner() const { return owner_; }
  StagedSnapshot& Stage() { return *stage_; }
  [[nodiscard]] std::error_code Seal() { return stage_->SealLocal(std::move(manifest_)); }

 private:
  std::string directory_;
  SnapshotManifest manifest_{};
  LocalSnapshots* owner_ = nullptr;
  std::unique_ptr<StagedSnapshot> stage_;
};

class Reader final : public ::braft::SnapshotReader {
 public:
  Reader(const fs::path& directory, const SnapshotManifest& manifest)
      : directory_(directory.string()), manifest_(manifest) {}
  Reader(LocalSnapshots* owner, PublishedSnapshot snapshot, detail::File lock, butil::EndPoint address,
         std::shared_ptr<const SnapshotRateLimit> rate)
      : directory_(snapshot.directory.string()),
        manifest_(std::move(snapshot.manifest)),
        owner_(owner),
        lock_(std::move(lock)),
        address_(address),
        rate_(std::move(rate)) {}

  std::string get_path() override { return directory_; }
  void list_files(std::vector<std::string>* names) override { ListFiles(manifest_.files, names); }
  int get_file_meta(const std::string& name, google::protobuf::Message* result) override {
    return GetFileMeta(manifest_.files, name, result);
  }

  int load_meta(::braft::SnapshotMeta* result) override {
    result->Clear();
    result->set_last_included_index(manifest_.index);
    result->set_last_included_term(manifest_.term);
    for (const auto& peer : manifest_.peers) {
      result->add_peers(peer);
    }

    for (const auto& peer : manifest_.old_peers) {
      result->add_old_peers(peer);
    }

    return 0;
  }

  std::string generate_uri_for_copy() override {
    std::scoped_lock lock(export_mutex_);
    if (exported_.reader) {
      return exported_.uri;
    }

    auto runtime = address_.port > 0 ? FindRuntime(address_) : nullptr;
    if (!runtime) {
      return {};
    }

    const PublishedSnapshot snapshot{.directory = directory_, .manifest = manifest_};
    const auto address = butil::endpoint2str(address_);
    if (runtime->ExportSnapshot(snapshot, address.c_str(), exported_, rate_)) {
      return {};
    }

    return exported_.uri;
  }
  LocalSnapshots* Owner() const { return owner_; }
  const SnapshotManifest& Manifest() const { return manifest_; }

 private:
  std::string directory_;
  SnapshotManifest manifest_;
  LocalSnapshots* owner_ = nullptr;
  detail::File lock_{-1};
  butil::EndPoint address_;
  std::shared_ptr<const SnapshotRateLimit> rate_;
  std::mutex export_mutex_;
  SnapshotExport exported_;
};

#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
// Stock objects keep their layout. The backing objects own the stage,
// directory pin and export.
template <typename Base, typename Backing>
class SnapshotHandles {
 public:
  void Add(const Base* key, std::unique_ptr<Backing> backing) {
    std::scoped_lock lock(mutex_);
    handles_.emplace(key, std::move(backing));
  }

  std::shared_ptr<Backing> Find(const Base* key) {
    std::scoped_lock lock(mutex_);
    const auto found = handles_.find(key);
    return found != handles_.end() ? found->second : nullptr;
  }

  void Remove(const Base* key) {
    typename decltype(handles_)::node_type closing;
    {
      std::scoped_lock lock(mutex_);
      closing = handles_.extract(key);
    }
  }

 private:
  std::mutex mutex_;
  std::map<const Base*, std::shared_ptr<Backing>> handles_;
};

SnapshotHandles<::braft::SnapshotReader, Reader>& Readers() {
  static auto* const readers = new SnapshotHandles<::braft::SnapshotReader, Reader>;
  return *readers;
}

SnapshotHandles<::braft::SnapshotWriter, Writer>& Writers() {
  static auto* const writers = new SnapshotHandles<::braft::SnapshotWriter, Writer>;
  return *writers;
}

#ifdef QUORUMKIT_BRAFT_FILE_COPIER
struct CopyHandle {
  explicit CopyHandle(std::unique_ptr<::braft::SnapshotCopier> copier) : worker(std::move(copier)) {}

  std::unique_ptr<::braft::SnapshotCopier> worker;
  std::mutex mutex;
  bool joined = false;
};

SnapshotHandles<::braft::SnapshotCopier, CopyHandle>& Copies() {
  static auto* const copies = new SnapshotHandles<::braft::SnapshotCopier, CopyHandle>;
  return *copies;
}
#endif
#endif

LocalSnapshots* ReaderOwner(::braft::SnapshotReader* reader) {
  if (auto* local = dynamic_cast<Reader*>(reader)) {
    return local->Owner();
  }

#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  if (const auto local = Readers().Find(reader)) {
    return local->Owner();
  }
#endif
  return nullptr;
}

std::error_code CheckSnapshotPath(const fs::path& path, detail::MissingDirectory missing) {
  return detail::CheckStoragePaths({.snapshot = path}, missing, {.log = true, .hard_state = true});
}

detail::File OpenParent(const fs::path& path) {
  return detail::File(
      open(path.has_parent_path() ? path.parent_path().c_str() : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
}

class LocalSnapshots final : public ::braft::SnapshotStorage {
 public:
  using ReaderFactory = ::braft::SnapshotReader* (*)(std::unique_ptr<Reader>);

  explicit LocalSnapshots(fs::path path) : path_(std::move(path)) {}

  int init() override { return Init(nullptr); }

  int Init(ReaderFactory factory) {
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

  ::braft::SnapshotWriter* create() override { return CreateWriter().release(); }

  std::unique_ptr<Writer> CreateWriter() {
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

  int close(::braft::SnapshotWriter* writer) override {
    auto* local = dynamic_cast<Writer*>(writer);
    if (!local || local->Owner() != this) {
      return EINVAL;
    }

    const std::unique_ptr<Writer> closing(local);
    return CloseWriter(*closing);
  }

  int CloseWriter(Writer& writer) {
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

  ::braft::SnapshotReader* open() override { return OpenAt({}); }

  ::braft::SnapshotReader* OpenAt(butil::EndPoint address) {
    std::scoped_lock lock(mutex_);
    if (const int error = Ready()) {
      errno = error;
      return nullptr;
    }

    return WrapReader(OpenLatest(address));
  }

  int close(::braft::SnapshotReader* reader) override {
    std::scoped_lock lock(mutex_);
    if (ReaderOwner(reader) != this) {
      return EINVAL;
    }

    delete reader;
    return failed_ ? 0 : PruneOld().value();
  }

  ::braft::SnapshotReader* copy_from(const std::string& uri) override;
  ::braft::SnapshotCopier* start_to_copy_from(const std::string& uri) override { return StartCopy(uri, {}); }
  int close(::braft::SnapshotCopier* copier) override;

  ::braft::SnapshotCopier* StartCopy(const std::string& uri, butil::EndPoint address);

  int set_filter_before_copy_remote() override {
    std::scoped_lock lock(mutex_);
    reuse_files_ = true;
    return 0;
  }

  int set_snapshot_throttle(::braft::SnapshotThrottle* throttle) override {
    std::scoped_lock lock(mutex_);
    throttle_ = throttle;
    return 0;
  }

  int set_file_system_adaptor(::braft::FileSystemAdaptor* fs) override {
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
    if (fs == ::braft::default_file_system()) {
      return 0;
    }
#else
    (void)fs;
#endif
    return EOPNOTSUPP;
  }

  ::braft::SnapshotStorage* new_instance(const std::string& path) const override {
    const auto local = LocalPath(path, "");
    return local ? CreateLocalSnapshotStorage(*local) : nullptr;
  }

  butil::Status gc_instance(const std::string& path) const override {
    const auto local = LocalPath(path, "");
    return local ? DestroyLocalSnapshotStorage(*local) : butil::Status{EINVAL, "Invalid snapshot path"};
  }

 private:
  class Copier;

  ::braft::SnapshotReader* WrapReader(std::unique_ptr<Reader> reader) const {
    return reader && reader_factory_ ? reader_factory_(std::move(reader)) : reader.release();
  }

  std::unique_ptr<Reader> OpenLatest(butil::EndPoint address) {
    std::optional<PublishedSnapshot> snapshot;
    if (auto ec = detail::LoadRestorableSnapshot(path_, snapshot)) {
      errno = ec.value();
      return nullptr;
    }

    if (!snapshot) {
      errno = ENODATA;
      return nullptr;
    }

    detail::File directory(::open(snapshot->directory.c_str(), kDirectory));
    if (directory.Get() < 0 || directory.Lock(LOCK_SH | LOCK_NB) != 0) {
      return nullptr;
    }

    return std::make_unique<Reader>(this, std::move(*snapshot), std::move(directory), address,
                                    MakeSnapshotRateLimit(throttle_));
  }

  std::error_code Publish(StagedSnapshot& stage) {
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
      failed_ = stage.Published();
      return ec;
    }

    auto ec = PruneSnapshots(path_, stage.Manifest().index);
    failed_ = bool(ec);
    return ec;
  }

  std::error_code FinishCopy(StagedSnapshot& stage, std::stop_token stop, butil::EndPoint address,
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

  int Ready() const {
    if (failed_) {
      return EIO;
    }

    return locks_.empty() ? EINVAL : 0;
  }

  std::error_code PruneOld() {
    std::optional<PublishedSnapshot> latest;
    if (auto ec = detail::LoadRestorableSnapshot(path_, latest)) {
      return ec;
    }

    return latest ? PruneSnapshots(path_, latest->manifest.index) : std::error_code{};
  }

  fs::path path_;
  std::mutex mutex_;
  std::vector<detail::File> locks_;
  scoped_refptr<::braft::SnapshotThrottle> throttle_;
  ReaderFactory reader_factory_ = nullptr;
  bool reuse_files_ = false;
  bool failed_ = false;
};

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

class Completion final : public ::braft::Closure {
 public:
  void Run() override {
    const auto code = status().error_code();
    auto done = std::move(done_);
    done.set_value(code);
  }

  std::future<int> GetFuture() { return done_.get_future(); }

 private:
  std::promise<int> done_;
};

std::error_code SnapshotError(int code) {
  if (code < 0) {
    return std::make_error_code(std::errc::io_error);
  }

  return {code, std::generic_category()};
}

std::error_code RunSnapshotSave(::braft::StateMachine& machine, ::braft::SnapshotWriter& writer) {
  Completion done;
  auto result = done.GetFuture();
  machine.on_snapshot_save(&writer, &done);
  const auto code = result.get();
  return SnapshotError(code ? code : writer.error_code());
}

#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
// The installed braft headers define the layout of LocalSnapshotStorage.
// Keep the directory owner outside that object.
struct SnapshotStores {
  std::mutex mutex;
  std::map<const ::braft::LocalSnapshotStorage*, std::unique_ptr<LocalSnapshots>> stores;
};

SnapshotStores& Stores() {
  // A caller can destroy a static store after main has returned.
  static auto* const stores = new SnapshotStores;
  return *stores;
}

LocalSnapshots* Backing(const ::braft::LocalSnapshotStorage* key, const std::string& path) {
  auto& registry = Stores();
  std::scoped_lock lock(registry.mutex);
  if (const auto found = registry.stores.find(key); found != registry.stores.end()) {
    return found->second.get();
  }

  auto local = LocalPath(path, "");
  if (!local) {
    errno = EINVAL;
    return nullptr;
  }

  auto store = std::make_unique<LocalSnapshots>(std::move(*local));
  auto* result = store.get();
  registry.stores.emplace(key, std::move(store));
  return result;
}

void ReleaseBacking(const ::braft::LocalSnapshotStorage* key) {
  auto& registry = Stores();
  decltype(registry.stores)::node_type closing;
  {
    std::scoped_lock lock(registry.mutex);
    closing = registry.stores.extract(key);
  }
}
#endif

}  // namespace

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

std::error_code SaveSnapshot(::braft::StateMachine& machine, const std::filesystem::path& directory,
                             std::vector<SnapshotFile>& files) {
  Writer writer(directory);
  if (auto error = RunSnapshotSave(machine, writer)) {
    return error;
  }

  files = writer.TakeFiles();
  return {};
}

std::error_code SaveSnapshot(::braft::StateMachine& machine, ::braft::SnapshotWriter& writer,
                             const SnapshotManifest& manifest) {
  if (auto error = RunSnapshotSave(machine, writer)) {
    return error;
  }

  return SaveSnapshotMetadata(writer, manifest);
}

std::error_code SaveSnapshotMetadata(::braft::SnapshotWriter& writer, const SnapshotManifest& manifest) {
  ::braft::SnapshotMeta meta;
  meta.set_last_included_index(manifest.index);
  meta.set_last_included_term(manifest.term);
  for (const auto& peer : manifest.peers) {
    meta.add_peers(peer);
  }

  for (const auto& peer : manifest.old_peers) {
    meta.add_old_peers(peer);
  }

  return SnapshotError(writer.save_meta(meta));
}

std::error_code LoadSnapshot(::braft::StateMachine& machine, const std::filesystem::path& directory,
                             const SnapshotManifest& manifest) {
  Reader reader(directory, manifest);
  return SnapshotError(machine.on_snapshot_load(&reader));
}

}  // namespace quorumkit::braft::legacy

#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
namespace braft {
namespace {

namespace legacy = quorumkit::braft::legacy;

constexpr char kSnapshotMetadata[] = "/__raft_snapshot_meta";

}  // namespace

LocalSnapshotWriter::LocalSnapshotWriter(const std::string& path, FileSystemAdaptor* fs) : _path(path), _fs(fs) {}

LocalSnapshotWriter::~LocalSnapshotWriter() { legacy::Writers().Remove(this); }

int LocalSnapshotWriter::init() { return legacy::Writers().Find(this) ? 0 : EINVAL; }

int64_t LocalSnapshotWriter::snapshot_index() {
  return _meta_table.has_meta() ? _meta_table.meta().last_included_index() : 0;
}

int LocalSnapshotWriter::save_meta(const SnapshotMeta& meta) {
  if (!meta.IsInitialized()) {
    return -1;
  }

  _meta_table.set_meta(meta);
  return 0;
}

int LocalSnapshotWriter::add_file(const std::string& name, const google::protobuf::Message* metadata) {
  static const LocalFileMeta empty;
  const auto* local = metadata ? dynamic_cast<const LocalFileMeta*>(metadata) : &empty;
  if (!local || (local->has_source() && local->source() != FILE_SOURCE_LOCAL) ||
      !quorumkit::braft::detail::ValidSnapshotPayloadName(name)) {
    return -1;
  }

  return _meta_table.add_file(name, *local);
}

int LocalSnapshotWriter::remove_file(const std::string& name) { return _meta_table.remove_file(name); }

void LocalSnapshotWriter::list_files(std::vector<std::string>* files) { _meta_table.list_files(files); }

int LocalSnapshotWriter::get_file_meta(const std::string& name, google::protobuf::Message* meta) {
  auto* local = dynamic_cast<LocalFileMeta*>(meta);
  return !meta || local ? _meta_table.get_file_meta(name, local) : -1;
}

int LocalSnapshotWriter::sync() {
  if (!ok()) {
    return -1;
  }

  const int result = _meta_table.save_to_file(_fs.get(), _path + kSnapshotMetadata);
  if (result != 0) {
    set_error(EIO, "Cannot sync snapshot metadata");
  }

  return result;
}

LocalSnapshotReader::LocalSnapshotReader(const std::string& path, butil::EndPoint addr, FileSystemAdaptor* fs,
                                         SnapshotThrottle* throttle)
    : _path(path), _addr(addr), _reader_id(0), _fs(fs), _snapshot_throttle(throttle) {}

LocalSnapshotReader::~LocalSnapshotReader() { legacy::Readers().Remove(this); }

int LocalSnapshotReader::init() { return legacy::Readers().Find(this) ? 0 : EINVAL; }

int64_t LocalSnapshotReader::snapshot_index() {
  const auto reader = legacy::Readers().Find(this);
  return reader ? reader->Manifest().index : 0;
}

int LocalSnapshotReader::load_meta(SnapshotMeta* meta) {
  const auto reader = legacy::Readers().Find(this);
  return reader && meta ? reader->load_meta(meta) : -1;
}

std::string LocalSnapshotReader::generate_uri_for_copy() {
  const auto reader = legacy::Readers().Find(this);
  return reader ? reader->generate_uri_for_copy() : std::string{};
}

void LocalSnapshotReader::list_files(std::vector<std::string>* files) {
  if (const auto reader = legacy::Readers().Find(this); reader && files) {
    reader->list_files(files);
    std::ranges::sort(*files);
  }
}

int LocalSnapshotReader::get_file_meta(const std::string& filename, google::protobuf::Message* meta) {
  const auto reader = legacy::Readers().Find(this);
  return reader ? reader->get_file_meta(filename, meta) : -1;
}

#ifdef QUORUMKIT_BRAFT_FILE_COPIER
LocalSnapshotCopier::LocalSnapshotCopier()
    : _tid{},
      _cancelled(false),
      _filter_before_copy_remote(false),
      _fs(nullptr),
      _throttle(nullptr),
      _writer(nullptr),
      _storage(nullptr),
      _reader(nullptr),
      _cur_session(nullptr) {}

#ifdef QUORUMKIT_BRAFT_COPY_MODE_CONSTRUCTOR
LocalSnapshotCopier::LocalSnapshotCopier(bool copy_file) : LocalSnapshotCopier() { _copy_file = copy_file; }
#endif

LocalSnapshotCopier::~LocalSnapshotCopier() { legacy::Copies().Remove(this); }

int LocalSnapshotCopier::init(const std::string& uri) {
  if (legacy::Copies().Find(this)) {
    return EALREADY;
  }

  return _copier.init(uri, _fs, _throttle);
}

void LocalSnapshotCopier::cancel() {
  if (const auto copy = legacy::Copies().Find(this)) {
    copy->worker->cancel();
  }
}

void LocalSnapshotCopier::join() {
  const auto copy = legacy::Copies().Find(this);
  if (!copy) {
    return;
  }

  std::scoped_lock lock(copy->mutex);
  if (copy->joined) {
    return;
  }

  copy->worker->join();
  if (copy->worker->ok()) {
    _reader = copy->worker->get_reader();
  } else {
    set_error(copy->worker->error_code(), "%s", copy->worker->error_cstr());
  }

  copy->joined = true;
}
#endif

const char* LocalSnapshotStorage::_s_temp_path = "temp";

LocalSnapshotStorage::LocalSnapshotStorage(const std::string& path)
    : _path(path), _filter_before_copy_remote(false), _last_snapshot_index(0) {}

LocalSnapshotStorage::~LocalSnapshotStorage() { legacy::ReleaseBacking(this); }

int LocalSnapshotStorage::init() {
  auto* store = legacy::Backing(this, _path);
  if (!store) {
    return EINVAL;
  }

  return store->Init([](std::unique_ptr<legacy::Reader> reader) -> SnapshotReader* {
    std::unique_ptr<SnapshotReader> stock(new LocalSnapshotReader(reader->get_path(), {}, nullptr, nullptr));
    legacy::Readers().Add(stock.get(), std::move(reader));
    return stock.release();
  });
}

SnapshotWriter* LocalSnapshotStorage::create() {
  auto* store = legacy::Backing(this, _path);
  auto writer = store ? store->CreateWriter() : nullptr;
  if (!writer) {
    return nullptr;
  }

  std::unique_ptr<SnapshotWriter> stock(new LocalSnapshotWriter(writer->get_path(), default_file_system()));
  legacy::Writers().Add(stock.get(), std::move(writer));
  return stock.release();
}

int LocalSnapshotStorage::close(SnapshotWriter* writer) {
  auto* store = legacy::Backing(this, _path);
  const auto local = legacy::Writers().Find(writer);
  if (!store || !local || local->Owner() != store) {
    return EINVAL;
  }

  const std::unique_ptr<SnapshotWriter> closing(writer);
  if (!closing->ok()) {
    return closing->error_code();
  }

  auto& table = static_cast<LocalSnapshotWriter&>(*closing)._meta_table;
  if (!table.has_meta() || local->save_meta(table.meta()) != 0) {
    return EINVAL;
  }

  std::vector<std::string> files;
  table.list_files(&files);
  for (const auto& name : files) {
    LocalFileMeta meta;
    if (table.get_file_meta(name, &meta) != 0 || local->add_file(name, &meta) != 0) {
      return EINVAL;
    }
  }

  // Seal checks every payload and writes a fresh manifest. Drop any
  // metadata written by sync() before running that check.
  if (unlink((closing->get_path() + kSnapshotMetadata).c_str()) != 0 && errno != ENOENT) {
    return errno;
  }

  return store->CloseWriter(*local);
}

SnapshotReader* LocalSnapshotStorage::open() {
  auto* store = legacy::Backing(this, _path);
  return store ? store->OpenAt(_addr) : nullptr;
}

int LocalSnapshotStorage::close(SnapshotReader* reader) {
  auto* store = legacy::Backing(this, _path);
  return store ? store->close(reader) : EINVAL;
}

SnapshotReader* LocalSnapshotStorage::copy_from(const std::string& uri) {
  return legacy::WaitForCopy(*this, start_to_copy_from(uri));
}

SnapshotCopier* LocalSnapshotStorage::start_to_copy_from(const std::string& uri) {
  const bool copy_payload = []<class Store>(const Store& self) {
    if constexpr (requires { self._copy_file; }) {
      return self._copy_file;
    }

    return true;
  }(*this);
  if (!copy_payload) {
    errno = EOPNOTSUPP;
    return nullptr;
  }

  auto* store = legacy::Backing(this, _path);
  if (!store) {
    return nullptr;
  }

#ifdef QUORUMKIT_BRAFT_FILE_COPIER
  auto copier = std::make_unique<LocalSnapshotCopier>();
  copier->_storage = this;
  std::unique_ptr<SnapshotCopier> worker(store->StartCopy(uri, _addr));
  if (!worker) {
    return nullptr;
  }

  legacy::Copies().Add(copier.get(), std::make_unique<legacy::CopyHandle>(std::move(worker)));
  return copier.release();
#else
  return store->StartCopy(uri, _addr);
#endif
}

int LocalSnapshotStorage::close(SnapshotCopier* copier) {
#ifdef QUORUMKIT_BRAFT_FILE_COPIER
  auto* local = dynamic_cast<LocalSnapshotCopier*>(copier);
  if (!local || local->_storage != this) {
    return EINVAL;
  }

  delete local;
  return 0;
#else
  auto* store = legacy::Backing(this, _path);
  return store ? store->close(copier) : EINVAL;
#endif
}

int LocalSnapshotStorage::set_filter_before_copy_remote() {
  auto* store = legacy::Backing(this, _path);
  return store ? store->set_filter_before_copy_remote() : EINVAL;
}

int LocalSnapshotStorage::set_file_system_adaptor(FileSystemAdaptor* fs) {
  auto* store = legacy::Backing(this, _path);
  return store ? store->set_file_system_adaptor(fs) : EINVAL;
}

int LocalSnapshotStorage::set_snapshot_throttle(SnapshotThrottle* throttle) {
  auto* store = legacy::Backing(this, _path);
  return store ? store->set_snapshot_throttle(throttle) : EINVAL;
}

SnapshotStorage* LocalSnapshotStorage::new_instance(const std::string& path) const {
  const auto local = legacy::LocalPath(path, "");
  return local ? legacy::CreateLocalSnapshotStorage(*local) : nullptr;
}

butil::Status LocalSnapshotStorage::gc_instance(const std::string& path) const {
  const auto local = legacy::LocalPath(path, "");
  return local ? legacy::DestroyLocalSnapshotStorage(*local) : butil::Status{EINVAL, "Invalid snapshot path"};
}

}  // namespace braft
#endif
