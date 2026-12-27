#include "legacy_fixture.hpp"

namespace legacy_test {

struct SnapshotDisk {
  bool fail_remove = true;
  int removals = 0;
};

#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_SYSTEM)
class SnapshotFileSystem final : public braft::PosixFileSystemAdaptor {
 public:
  explicit SnapshotFileSystem(bool fail_sync) : fail_sync_(fail_sync) {}

  braft::FileAdaptor* open(const std::string& path, int flags, const google::protobuf::Message* meta,
                           butil::File::Error* error) override {
    assert(std::filesystem::path(path).filename() == "state");
    const auto* file = dynamic_cast<const braft::LocalFileMeta*>(meta);
    assert(file && file->user_meta() == "schema=1" && file->checksum() == "test-checksum");
    assert(file->source() == braft::FILE_SOURCE_LOCAL);
    if ((flags & O_ACCMODE) == O_RDONLY) {
      ++read_opens;
    } else {
      assert((flags & O_ACCMODE) == O_WRONLY);
      ++opens;
    }

    auto* opened = PosixFileSystemAdaptor::open(path, flags, meta, error);
    return opened ? new TestFile(*this, opened, *file) : nullptr;
  }

  bool open_snapshot(const std::string&) override {
    ++images_opened;
    return true;
  }

  void close_snapshot(const std::string&) override { ++images_closed; }

  std::atomic<int> read_opens = 0;
  std::atomic<int> reads = 0;
  std::atomic<int> images_opened = 0;
  std::atomic<int> images_closed = 0;
  std::atomic<int> opens = 0;
  std::atomic<int> syncs = 0;
  std::atomic<int> closes = 0;

 private:
  class TestFile final : public braft::FileAdaptor {
   public:
    TestFile(SnapshotFileSystem& fs, braft::FileAdaptor* file, const braft::LocalFileMeta& meta)
        : fs_(fs), file_(file), meta_(meta) {}

    ssize_t write(const butil::IOBuf& data, off_t offset) override { return file_->write(data, offset); }

    ssize_t read(butil::IOPortal* output, off_t offset, size_t size) override {
      assert(meta_.user_meta() == "schema=1" && meta_.checksum() == "test-checksum");
      ++fs_.reads;
      return file_->read(output, offset, size);
    }

    ssize_t size() override { return std::numeric_limits<ssize_t>::max(); }

    bool sync() override {
      ++fs_.syncs;
      return !fs_.fail_sync_ && file_->sync();
    }

    bool close() override {
      assert(meta_.user_meta() == "schema=1" && meta_.checksum() == "test-checksum");
      ++fs_.closes;
      return file_->close();
    }

   private:
    SnapshotFileSystem& fs_;
    std::unique_ptr<braft::FileAdaptor> file_;
    const braft::LocalFileMeta& meta_;
  };

  bool fail_sync_;
};

class SnapshotStorageWithFileSystem final : public braft::LocalSnapshotStorage {
 public:
  using LocalSnapshotStorage::LocalSnapshotStorage;

  int set_file_system_adaptor(braft::FileSystemAdaptor* fs) override {
    assert(!fs_ && dynamic_cast<SnapshotFileSystem*>(fs));
    fs_ = fs;
    return 0;
  }

  int set_snapshot_throttle(braft::SnapshotThrottle* throttle) override {
    assert(!has_throttle_ && throttle);
    has_throttle_ = true;
    return LocalSnapshotStorage::set_snapshot_throttle(throttle);
  }

  int init() override {
    assert(fs_ && has_throttle_);
    return LocalSnapshotStorage::init();
  }

 private:
  scoped_refptr<braft::FileSystemAdaptor> fs_;
  bool has_throttle_ = false;
};
#endif

class TestSnapshotStorage final : public braft::SnapshotStorage {
 public:
  explicit TestSnapshotStorage(SnapshotDisk& disk) : disk_(disk) {}

  int init() override {
    if (initialized_) {
      return EALREADY;
    }

    initialized_ = true;
    return 0;
  }

  braft::SnapshotWriter* create() override { return nullptr; }
  int close(braft::SnapshotWriter*) override { return ENOTSUP; }
  braft::SnapshotReader* open() override { return nullptr; }
  int close(braft::SnapshotReader*) override { return ENOTSUP; }
  braft::SnapshotReader* copy_from(const std::string&) override { return nullptr; }
  braft::SnapshotCopier* start_to_copy_from(const std::string&) override { return nullptr; }
  int close(braft::SnapshotCopier*) override { return ENOTSUP; }

  braft::SnapshotStorage* new_instance(const std::string& parameter) const override {
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_SYSTEM)
    if (parameter.starts_with("fs|")) {
      return new SnapshotStorageWithFileSystem(parameter.substr(3));
    }
#endif
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
    const auto sep = parameter.find('|');
    if (sep != std::string::npos) {
      butil::EndPoint address;
      assert(butil::str2endpoint(parameter.substr(0, sep).c_str(), &address) == 0);
      auto* local = new braft::LocalSnapshotStorage(parameter.substr(sep + 1));
      local->set_server_addr(address);
      return local;
    }
#endif
#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
    if (parameter.starts_with('/')) {
      return braft::SnapshotStorage::create("local://" + parameter);
    }
#endif
    return parameter == "test-snapshot" ? new TestSnapshotStorage(disk_) : nullptr;
  }

  butil::Status gc_instance(const std::string& parameter) const override {
    assert(parameter == "test-snapshot");
    ++disk_.removals;
    return disk_.fail_remove ? butil::Status(EIO, "Could not remove snapshot") : butil::Status{};
  }

 private:
  SnapshotDisk& disk_;
  bool initialized_ = false;
};

#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
class TestThrottle final : public braft::SnapshotThrottle {
 public:
  explicit TestThrottle(bool sender, int64_t retry_ms = 5) : sender_(sender), retry_ms_(retry_ms) {}

  size_t throttled_by_throughput(int64_t bytes) override {
    return ++reservations == 1 ? 0 : static_cast<size_t>(std::min<int64_t>(bytes, 13));
  }

  bool add_one_more_task(bool sender) override {
    assert(sender == sender_);
    if (++attempts == 1) {
      return false;
    }

    ++active;
    return true;
  }

  void finish_one_task(bool sender) override { assert(sender == sender_ && active.fetch_sub(1) > 0); }

  int64_t get_retry_interval_ms() override { return retry_ms_; }

  std::atomic<int> attempts = 0;
  std::atomic<int> active = 0;
  std::atomic<int> reservations = 0;

 private:
  bool sender_;
  int64_t retry_ms_;
};

void CreateLocalSnapshots() {
  DataDirectory data;
  const auto path = data.Path() / "snapshot";
  const auto uri = "local://" + path.string();
  const auto create = [&] { return std::unique_ptr<braft::SnapshotStorage>(braft::SnapshotStorage::create(uri)); };
  auto store = create();
  assert(store && !std::filesystem::exists(path));
  assert(store->init() == 0);
  assert(!store->open() && errno == ENODATA);

  const auto write = [](braft::SnapshotStorage& storage, int64_t index, std::string_view payload) {
    auto* writer = storage.create();
    assert(writer);
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
    auto* local = dynamic_cast<braft::LocalSnapshotWriter*>(writer);
    assert(local && local->init() == 0 && local->snapshot_index() == 0);
    assert(local->file_system() == braft::default_file_system());
#endif

    const auto directory = std::filesystem::path(writer->get_path());
    std::filesystem::create_directory(directory / "nested");
    std::ofstream(directory / "nested/state") << payload;

    braft::LocalFileMeta file;
    file.set_checksum("checksum");
    file.set_user_meta("application meta");
    for (const auto* name : {"", "nested//state", "nested/./state", "nested/", "__raft_snapshot_meta",
                             "__raft_snapshot_meta.tmp", "__raft_snapshot_meta.quorumkit.tmp"}) {
      assert(writer->add_file(name, &file) != 0);
    }
    assert(writer->add_file(std::string("state\0copy", 10), &file) != 0);

    assert(writer->add_file("nested/state", &file) == 0);
    assert(writer->add_file("nested/state", &file) != 0);

    braft::SnapshotMeta meta;
    meta.set_last_included_index(index);
    meta.set_last_included_term(2);
    meta.add_peers("127.0.0.1:8500:7");
    meta.add_old_peers("127.0.0.1:8501:7");
    assert(writer->save_meta(meta) == 0);
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
    assert(local->snapshot_index() == index && local->sync() == 0);
    braft::LocalSnapshotMetaTable saved;
    assert(saved.load_from_file(local->file_system(), (directory / "__raft_snapshot_meta").string()) == 0);
    assert(saved.has_meta() && saved.meta().last_included_index() == index);
    assert(saved.get_file_meta("nested/state", &file) == 0 && file.user_meta() == "application meta");
    assert(writer->remove_file("nested/state") == 0 && writer->get_file_meta("nested/state", nullptr) != 0);
    assert(writer->add_file("nested/state", &file) == 0);
#endif

    assert(storage.close(writer) == 0);
  };

  const auto read = [](braft::SnapshotReader& reader, int64_t index, std::string_view expected) {
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
    auto* local = dynamic_cast<braft::LocalSnapshotReader*>(&reader);
    assert(local && local->init() == 0 && local->snapshot_index() == index);
#endif

    braft::SnapshotMeta meta;
    assert(reader.load_meta(&meta) == 0 && meta.last_included_index() == index && meta.last_included_term() == 2);
    assert(meta.peers_size() == 1 && meta.peers(0) == "127.0.0.1:8500:7");
    assert(meta.old_peers_size() == 1 && meta.old_peers(0) == "127.0.0.1:8501:7");
    std::vector<std::string> files;
    reader.list_files(&files);
    assert(files == std::vector<std::string>{"nested/state"});

    braft::LocalFileMeta payload;
    assert(reader.get_file_meta(files.front(), &payload) == 0);
    assert(payload.checksum() == "checksum" && payload.user_meta() == "application meta");
    std::string bytes;
    std::ifstream(std::filesystem::path(reader.get_path()) / files.front()) >> bytes;
    assert(bytes == expected);
  };

  write(*store, 4, "first");
  auto* old = store->open();
  assert(old);
  const auto old_path = old->get_path();
  write(*store, 5, "second");
  read(*old, 4, "first");

  auto busy = create();
  assert(busy && busy->init() != 0);
  assert(busy->close(old) == EINVAL);

  auto* incomplete = store->create();
  assert(incomplete);
  const auto incomplete_path = incomplete->get_path();
  assert(busy->close(incomplete) == EINVAL && std::filesystem::exists(incomplete_path));
  assert(store->close(incomplete) != 0);
  assert(!std::filesystem::exists(incomplete_path));

#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  auto* failed = dynamic_cast<braft::LocalSnapshotWriter*>(store->create());
  assert(failed);
  const auto failed_path = std::filesystem::path(failed->get_path());
  assert(std::filesystem::create_directory(failed_path / "__raft_snapshot_meta.tmp"));
  assert(failed->sync() != 0 && failed->error_code() == EIO);
  assert(store->close(failed) == EIO && !std::filesystem::exists(failed_path));
#endif

  assert(!braft::SnapshotStorage::destroy(uri).ok());
  assert(store->close(old) == 0 && !std::filesystem::exists(old_path));
  store.reset();

  assert(busy->init() == 0);
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  Server serving;
  auto* local = dynamic_cast<braft::LocalSnapshotStorage*>(busy.get());
  assert(local);
  local->set_server_addr(serving.peer().addr);
#endif

  auto* latest = busy->open();
  assert(latest);
  read(*latest, 5, "second");
  std::error_code ec;
  auto files = quorumkit::braft::SnapshotFiles::Open(latest->get_path(), {.reader_id = -15}, ec);
  assert(files && !ec);
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  const auto offered = latest->generate_uri_for_copy();
  assert(!offered.empty() && latest->generate_uri_for_copy() == offered);
  braft::LocalSnapshotStorage sink((data.Path() / "served").string());
  assert(sink.init() == 0);
  const auto refuse_manifest_only = [&]<class Storage>(Storage& storage) {
    if constexpr (requires { storage.set_copy_file(false); }) {
      storage.set_copy_file(false);
      assert(!storage.copy_from(offered) && errno == EOPNOTSUPP);
      storage.set_copy_file(true);
    }
  };
  refuse_manifest_only(sink);

  auto* transferred = sink.copy_from(offered);
  assert(transferred);
  read(*transferred, 5, "second");
  assert(sink.close(transferred) == 0);
#endif

  assert(busy->close(latest) == 0);
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  assert(!sink.copy_from(offered) && errno == ENOENT);
#endif
  busy.reset();

  std::atomic<bool> retry_next{true};
  std::atomic<bool> pause_next{false};
  std::promise<void> paused;
  std::promise<void> resume;
  auto resumed = resume.get_future();
  auto service = quorumkit::braft::MakeFileRpcService([&](auto method, auto packet, auto reply) {
    assert(method == quorumkit::braft::RpcMethod::kGetFile);
    if (retry_next.exchange(false)) {
      reply(std::make_error_code(std::errc::resource_unavailable_try_again), {});
      return;
    }

    if (pause_next.exchange(false)) {
      paused.set_value();
      assert(resumed.wait_for(kWait) == std::future_status::ready);
    }

    quorumkit::braft::RpcPacket response;
    auto ec = files->GetFile(packet, response);
    reply(ec, std::move(response));
  });
  brpc::Server server;
  assert(server.AddService(service.get(), brpc::SERVER_DOESNT_OWN_SERVICE) == 0);
  brpc::ServerOptions options;
  options.has_builtin_services = false;
  assert(server.Start("127.0.0.1:0", &options) == 0);
  const auto remote = "remote://" + std::string(butil::endpoint2str(server.listen_address()).c_str()) + "/-15";
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_COPIER)
  braft::LocalSnapshotCopier idle;
  assert(idle.init(remote) == 0);
  idle.join();
  assert(!idle.get_reader());

  [&]<class Copier>(const Copier&) {
    if constexpr (requires { Copier(false); }) {
      Copier metadata_only(false);
      assert(metadata_only.init(remote) == 0);
      metadata_only.cancel();
      metadata_only.join();
      assert(!metadata_only.get_reader());
    }
  }(idle);
#endif

  const auto copy_uri = "local://" + (data.Path() / "copy").string();
  std::unique_ptr<braft::SnapshotStorage> copy(braft::SnapshotStorage::create(copy_uri));
  assert(copy && copy->init() == 0);
  scoped_refptr<TestThrottle> throttle(new TestThrottle(false));
  assert(copy->set_snapshot_throttle(throttle.get()) == 0);
  auto* copied = copy->copy_from(remote);
  assert(copied);
  read(*copied, 5, "second");
  assert(copy->close(copied) == 0);

  auto* copier = copy->start_to_copy_from(remote);
  assert(copier);
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_COPIER)
  assert(dynamic_cast<braft::LocalSnapshotCopier*>(copier));
  assert(sink.close(copier) == EINVAL);
#endif

  copier->join();
  assert(copier->ok());
  copied = copier->get_reader();
  copier->join();
  assert(copied && copier->get_reader() == copied && copy->close(copier) == 0);
  read(*copied, 5, "second");
  assert(copy->close(copied) == 0);

  assert(throttle->reservations >= 3 && throttle->attempts == 0);
  assert(copy->set_snapshot_throttle(nullptr) == 0);
  assert(!copy->start_to_copy_from("file:///tmp/snapshot") && errno == EINVAL);
  write(*copy, 6, "newer");
  assert(!copy->copy_from(remote) && errno == ESTALE);
  auto* current = copy->open();
  assert(current);
  read(*current, 6, "newer");
  assert(copy->close(current) == 0);

  pause_next = true;
  auto* canceled = copy->start_to_copy_from(remote);
  assert(canceled && paused.get_future().wait_for(kWait) == std::future_status::ready);
  canceled->cancel();
  auto finished = std::async(std::launch::async, [canceled] { canceled->join(); });
  const auto joined = finished.wait_for(5s);
  resume.set_value();
  finished.get();
  assert(joined == std::future_status::ready && canceled->error_code() == ECANCELED && !canceled->get_reader());
  assert(copy->close(canceled) == 0);

  server.Stop(0);
  server.Join();
  files.reset();

  assert(braft::SnapshotStorage::destroy(uri).ok() && !std::filesystem::exists(path));
  assert(braft::SnapshotStorage::destroy(uri).ok());
}
#endif

void CreateRegisteredSnapshots() {
  static SnapshotDisk disk;
  static const TestSnapshotStorage extension(disk);
  braft::snapshot_storage_extension()->RegisterOrDie("factory-snapshot", &extension);

  const std::string uri = " factory-snapshot ://test- snapshot";
  std::unique_ptr<braft::SnapshotStorage> store(braft::SnapshotStorage::create(uri));
  assert(store && store->init() == 0);
  store.reset();

  const auto status = braft::SnapshotStorage::destroy(uri);
  assert(status.error_code() == EIO && status.error_str() == "Could not remove snapshot");
  assert(!braft::SnapshotStorage::create("factory-snapshot://rejected"));
  assert(!braft::SnapshotStorage::create("factory-snapshot"));
  assert(braft::SnapshotStorage::destroy("factory-snapshot").error_code() == EINVAL);
}

#ifdef QUORUMKIT_BRAFT_GC
void RemoveRegisteredSnapshots() {
  static SnapshotDisk disk;
  static const TestSnapshotStorage extension(disk);
  braft::snapshot_storage_extension()->RegisterOrDie("gc-snapshot", &extension);

  DataDirectory directory;
  Server server;
  App app;
  braft::Node node("remove-snapshot", server.peer());
  auto options = directory.Options(app);
  options.initial_conf.add_peer(server.peer());
  assert(node.init(options) == 0);
  app.WaitForLeader();
  assert(Submit(node, "last write") == 0);

  const braft::GCOptions gc{.vgid = "remove-snapshot_7",
                            .log_uri = options.log_uri,
                            .raft_meta_uri = options.raft_meta_uri,
                            .snapshot_uri = " gc-snapshot ://test- snapshot"};
  assert(braft::gc_raft_data(gc) == -1 && (errno == EAGAIN || errno == EWOULDBLOCK));
  assert(disk.removals == 0);
  node.shutdown(nullptr);
  node.join();

  const auto log = directory.Path() / "log";
  const auto meta = directory.Path() / "raft_meta";
  const auto staging = directory.Path() / "log.snapshot-stage";
  const auto abandoned = staging / "stage.abc123";
  const auto notes = staging / "notes";
  std::filesystem::create_directories(abandoned);
  std::ofstream(abandoned / "partial") << "unfinished download";
  std::ofstream(notes) << "leave this alone";

  assert(braft::gc_raft_data(gc) == -1 && errno == EIO);
  assert(disk.removals == 1 && std::filesystem::exists(log) && std::filesystem::exists(meta));
  assert(std::filesystem::exists(abandoned / "partial") && std::filesystem::exists(notes));

  disk.fail_remove = false;
  assert(braft::gc_raft_data(gc) == -1 && errno == ENOTEMPTY);
  assert(disk.removals == 2 && std::filesystem::exists(log) && std::filesystem::exists(meta));
  assert(!std::filesystem::exists(abandoned) && std::filesystem::exists(notes));

  assert(std::filesystem::remove(notes));
  assert(braft::gc_raft_data(gc) == 0);
  assert(disk.removals == 3 && !std::filesystem::exists(log) && !std::filesystem::exists(meta));
  assert(!std::filesystem::exists(staging));
}
#endif

#ifdef QUORUMKIT_BRAFT_CPP_SNAPSHOTS
void FailBootstrapSnapshot() {
  DataDirectory directory;
  App seed({"checkpoint"});
  seed.fail_snapshot = true;
  const auto options = OptionsForBootstrap(directory.Path(), braft::PeerId("127.0.0.1:8401:7"), seed, 42);
  assert(braft::bootstrap(options) == -1);
  assert(seed.closed == 1);
  assert(std::filesystem::is_empty(directory.Path() / "raft_meta"));
  assert(std::filesystem::is_empty(directory.Path() / "snapshot"));

  // Only the empty log index was written. A new state machine can retry.
  App retry({"checkpoint"});
  const auto retry_options = OptionsForBootstrap(directory.Path(), braft::PeerId("127.0.0.1:8401:7"), retry, 42);
  assert(braft::bootstrap(retry_options) == 0 && retry.closed == 1);
}

void BootstrapRegisteredSnapshot() {
  static SnapshotDisk disk;
  static const TestSnapshotStorage extension(disk);
  braft::snapshot_storage_extension()->RegisterOrDie("bootstrap-snapshot", &extension);

  DataDirectory directory;
  DataDirectory images;
  Server server;
  const auto log = directory.Path() / "log";
  const auto meta = directory.Path() / "raft_meta";
  const auto snapshot = images.Path() / "snapshot";
  std::filesystem::create_directory(log);
  std::filesystem::create_directory(meta);
  const auto uri = "bootstrap-snapshot://" + snapshot.string();

  App seed({"checkpoint"});
  auto bootstrap = OptionsForBootstrap(directory.Path(), server.peer(), seed, 42);
  bootstrap.snapshot_uri = uri;
  seed.fail_snapshot = true;
  assert(braft::bootstrap(bootstrap) == -1 && seed.closed == 1);
  assert(std::filesystem::is_empty(meta) && std::filesystem::is_empty(snapshot));

  App retry({"checkpoint"});
  bootstrap.fsm = &retry;
  assert(braft::bootstrap(bootstrap) == 0 && retry.closed == 1);
  assert(!std::filesystem::exists(directory.Path() / "snapshot"));

  DataDirectory other;
  std::filesystem::create_directory(other.Path() / "log");
  std::filesystem::create_directory(other.Path() / "raft_meta");
  App stale({"stale"});
  auto duplicate = OptionsForBootstrap(other.Path(), server.peer(), stale, 43);
  duplicate.snapshot_uri = uri;
  assert(braft::bootstrap(duplicate) == -1 && stale.closed == 0);
  assert(std::filesystem::is_empty(other.Path() / "raft_meta"));

  const auto options_for = [&](App& app) {
    auto options = directory.Options(app);
    options.snapshot_uri = uri;
    options.snapshot_interval_s = 0;
    return options;
  };
  {
    App app;
    braft::Node node("bootstrap-snapshot", server.peer());
    assert(node.init(options_for(app)) == 0 && app.restores == 1);
    assert(app.WaitForLeader() > 1);
    assert(Submit(node, "new write") == 0);
    app.WaitForDataAndVoters({"checkpoint", "new write"}, 1);

    Done refused;
    app.fail_snapshot = true;
    node.snapshot(&refused);
    assert(refused.Result() == EIO);

    Done saved;
    node.snapshot(&saved);
    assert(saved.Result() == 0);
    node.shutdown(nullptr);
    node.join();
    assert(app.closed == 1);
  }

  App reopened;
  braft::Node node("bootstrap-snapshot", server.peer());
  assert(node.init(options_for(reopened)) == 0 && reopened.restores == 1);
  assert(reopened.RestoredVoters() == std::vector{server.peer()});
  reopened.WaitForDataAndVoters({"checkpoint", "new write"}, 1);
}

void SkipSnapshotsBelowMinimumGap() {
  GFLAGS_NAMESPACE::FlagSaver flags;
  DataDirectory directory;
  Server server;
  const auto snapshots = directory.Path() / "snapshot";
  const auto options_for = [&](App& app) {
    auto options = directory.Options(app);
    options.initial_conf.add_peer(server.peer());
    options.snapshot_uri = directory.SnapshotUri();
    options.snapshot_interval_s = 0;
    return options;
  };
  const auto capture = [](braft::Node& node) {
    Done saved;
    node.snapshot(&saved);
    assert(saved.Result() == 0);
  };
  const auto index = [&]() -> int64_t {
    std::optional<quorumkit::braft::PublishedSnapshot> latest;
    assert(!quorumkit::braft::LoadLatestSnapshot(snapshots, latest));
    return latest ? latest->manifest.index : 0;
  };

  {
    App app;
    braft::Node node("snapshot-gap", server.peer());
    assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_do_snapshot_min_index_gap", "0").empty());
    assert(node.init(options_for(app)) == EINVAL);
    assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_do_snapshot_min_index_gap", "3").empty());
    assert(node.init(options_for(app)) == 0);
    app.WaitForLeader();
    assert(Submit(node, "one") == 0);
    capture(node);
    assert(index() == 0);

    assert(Submit(node, "two") == 0);
    capture(node);
    assert(index() == 3);
    assert(Submit(node, "three") == 0);
    capture(node);
    assert(index() == 3);
    node.shutdown(nullptr);
    node.join();
  }

  App app;
  braft::Node node("snapshot-gap", server.peer());
  assert(node.init(options_for(app)) == 0);
  app.WaitForLeader();
  capture(node);
  assert(index() == 3);
  assert(Submit(node, "four") == 0);
  capture(node);
  assert(index() == 6);
}

void CaptureAndReopen(bool separate) {
  DataDirectory directory;
  DataDirectory snapshots;
  Server server;
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
  scoped_refptr<braft::FileSystemAdaptor> fs = braft::default_file_system();
#endif
  if (separate) {
    std::filesystem::create_directory(directory.Path() / "log");
    std::filesystem::create_directory(directory.Path() / "raft_meta");
    std::filesystem::create_directory(snapshots.Path() / "snapshot");
  }

  const auto make_options = [&](App& app) {
    auto options = directory.Options(app);
    options.snapshot_uri = (separate ? snapshots : directory).SnapshotUri();
    options.snapshot_interval_s = 0;
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
    options.snapshot_file_system_adaptor = &fs;
#endif
    return options;
  };
  {
    App app;
    braft::Node node("snapshots", server.peer());
    auto options = make_options(app);
    options.initial_conf.add_peer(server.peer());
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
    class CustomFileSystem final : public braft::PosixFileSystemAdaptor {};
    scoped_refptr<braft::FileSystemAdaptor> custom = new CustomFileSystem;
    auto unsupported = options;
    unsupported.snapshot_file_system_adaptor = &custom;
    assert(node.init(unsupported) == ENOTSUP);
#endif
    assert(node.init(options) == 0);
    (void)app.WaitForLeader();
    assert(Submit(node, "checkpoint") == 0);

    app.fail_snapshot = true;
    Done failed;
    node.snapshot(&failed);
    assert(failed.Result() == EIO);

    Done saved;
    node.snapshot(&saved);
    assert(saved.Result() == 0);
    assert(Submit(node, "suffix") == 0);
  }

  if (!separate) {
    App failed;
    failed.fail_restore = true;
    braft::Node node("snapshots", server.peer());
    assert(node.init(make_options(failed)) == EIO);
    assert(failed.restores == 1 && failed.RestoredVoters().empty());
  }

  App recovered;
  braft::Node node("snapshots", server.peer());
  assert(node.init(make_options(recovered)) == 0 && recovered.restores == 1);
  assert(recovered.RestoredVoters() == std::vector{server.peer()});
  (void)recovered.WaitForLeader();
  assert(Submit(node, "reopened") == 0);
  recovered.WaitForDataAndVoters({"checkpoint", "suffix", "reopened"}, 1);

  braft::UserLog log;
  assert(node.read_committed_user_log(1, &log).error_code() == braft::ELOGDELETED);
  braft::NodeStatus status;
  node.get_status(&status);
  assert(node.read_committed_user_log(status.first_index, &log).ok());
  assert(log.log_data().to_string() == "suffix");
  node.shutdown(nullptr);
  node.join();

  if (!separate) {
    std::optional<quorumkit::braft::PublishedSnapshot> joint;
    assert(!quorumkit::braft::LoadLatestSnapshot(directory.Path() / "snapshot", joint) && joint);
    joint->manifest.old_peers = {server.peer().to_string(), "127.0.0.1:1:7"};
    assert(!quorumkit::braft::SaveSnapshotManifest(joint->directory, joint->manifest));

    App restored;
    braft::Node joint_node("snapshots", server.peer());
    assert(joint_node.init(make_options(restored)) == 0);
    assert(restored.restores == 1 && restored.RestoredVoters().empty());
  }

#ifdef QUORUMKIT_BRAFT_GC
  const auto snapshot_dir = (separate ? snapshots : directory).Path() / "snapshot";
  std::optional<quorumkit::braft::PublishedSnapshot> latest;
  assert(!quorumkit::braft::LoadLatestSnapshot(snapshot_dir, latest) && latest);
  std::error_code error;
  auto reader = quorumkit::braft::SnapshotFiles::Open(latest->directory, {.reader_id = 1}, error);
  assert(reader && !error);

  const auto options = make_options(recovered);
  const braft::GCOptions gc{.vgid = "snapshots_7",
                            .log_uri = options.log_uri,
                            .raft_meta_uri = options.raft_meta_uri,
                            .snapshot_uri = options.snapshot_uri};
  assert(braft::gc_raft_data(gc) == -1 && errno == EWOULDBLOCK);
  assert(std::filesystem::exists(latest->directory));
  assert(std::filesystem::exists(directory.Path() / "log"));
  reader.reset();
  assert(braft::gc_raft_data(gc) == 0);
  assert(!std::filesystem::exists(snapshot_dir));
#endif
}

void LimitSnapshotThroughput() {
  GFLAGS_NAMESPACE::FlagSaver restore_flags;
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_max_install_snapshot_tasks_num", "1").empty());
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_minimal_throttle_threshold_mb", "0").empty());
  scoped_refptr<braft::ThroughputSnapshotThrottle> throttle = new braft::ThroughputSnapshotThrottle(128, 1);
  assert(throttle->get_throughput() == 128 && throttle->get_cycle() == 1);
  assert(throttle->throttled_by_throughput(256) == 128);
  throttle->return_unused_throughput(128, 32, 0);
  assert(throttle->throttled_by_throughput(64) == 64);

  assert(throttle->add_one_more_task(false));
  assert(!throttle->add_one_more_task(false));
  assert(throttle->add_one_more_task(true));
  throttle->finish_one_task(true);
  assert(!throttle->add_one_more_task(false));
  throttle->finish_one_task(false);
  assert(throttle->add_one_more_task(false));
  throttle->finish_one_task(false);
}

void CatchUpFromSnapshot(SnapshotCatchUp scenario) {
  const bool registered = scenario != SnapshotCatchUp::kLocal;
  const bool stop_sender = scenario == SnapshotCatchUp::kStopSender;
  DataDirectory leader_directory;
  DataDirectory learner_directory;
  Server leader_server;
  Server learner_server;
  App leader_app;
  App learner_app;

  // The two-voter group needs both disks to finish a write. Give a
  // slow sync time to finish. Keep the download pause longer than a
  // full election timeout, including the largest possible jitter.
  constexpr int kElectionMs = 750;
  constexpr int kRetryMs = 2 * kElectionMs + 100;

  scoped_refptr<TestThrottle> send = new TestThrottle(true);
  scoped_refptr<TestThrottle> receive = new TestThrottle(false, kRetryMs);
  scoped_refptr<braft::SnapshotThrottle> send_policy = send.get();
  scoped_refptr<braft::SnapshotThrottle> receive_policy = receive.get();
  braft::Node leader("catchup", leader_server.peer());
  braft::Node learner("catchup", learner_server.peer());

  static SnapshotDisk disk;
  static const TestSnapshotStorage extension(disk);
  if (registered) {
    [[maybe_unused]] static const bool installed = [] {
      braft::snapshot_storage_extension()->RegisterOrDie("catchup-snapshot", &extension);
      return true;
    }();
  }

  auto options = leader_directory.Options(leader_app);
  options.initial_conf.add_peer(leader_server.peer());
  options.snapshot_uri = leader_directory.SnapshotUri();
  bool registered_sender = false;
  std::string checkpoint = "checkpoint";
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_READER)
  scoped_refptr<SnapshotFileSystem> send_fs;
  scoped_refptr<braft::FileSystemAdaptor> send_adaptor;
#endif
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  if (registered) {
    const auto address = butil::endpoint2str(leader_server.peer().addr);
    std::filesystem::create_directory(leader_directory.Path() / "log");
    std::filesystem::create_directory(leader_directory.Path() / "raft_meta");
    options.snapshot_uri =
        "catchup-snapshot://" + std::string(address.c_str()) + "|" + (leader_directory.Path() / "snapshot").string();
    registered_sender = true;
#ifdef QUORUMKIT_BRAFT_FILE_READER
    if (scenario == SnapshotCatchUp::kFileSystem) {
      send_fs = new SnapshotFileSystem(false);
      send_adaptor = send_fs.get();
      options.snapshot_file_system_adaptor = &send_adaptor;
      options.snapshot_uri = "catchup-snapshot://fs|" + (leader_directory.Path() / "snapshot").string();
      registered_sender = false;
      checkpoint.append(26, 'x');
    }
#endif
  }
#endif
  options.snapshot_interval_s = 0;
  options.snapshot_throttle = &send_policy;
  options.election_timeout_ms = kElectionMs;

  // Allow one wait for the throttled download and one for the test
  // to stop the sender during restore. ExpireCatchupForOfflinePeer
  // checks what happens when the learner runs out of time.
  options.catchup_timeout_ms = std::chrono::milliseconds(2 * kWait).count();

  assert(leader.init(options) == 0);
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_READER)
  send_adaptor = nullptr;
#endif
  (void)leader_app.WaitForLeader();
  assert(Submit(leader, checkpoint.c_str()) == 0);

  Done saved;
  leader.snapshot(&saved);
  assert(saved.Result() == 0);
  assert(Submit(leader, "suffix") == 0);

  std::promise<void> restoring;
  auto entered = restoring.get_future();
  std::promise<void> finish_restore;
  auto release = finish_restore.get_future();
  learner_app.on_restore = [&] {
    braft::NodeStatus status;
    leader.get_status(&status);
    assert(status.stable_followers.empty() && status.unstable_followers.size() == 1);
    const auto& replication = status.unstable_followers.at(learner_server.peer());
    assert(replication.valid && replication.installing_snapshot && replication.flying_append_entries_size == 0);
    if (stop_sender) {
      restoring.set_value();
      assert(release.wait_for(kWait) == std::future_status::ready);
    }
  };

#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_SYSTEM)
  scoped_refptr<SnapshotFileSystem> custom_fs;
  scoped_refptr<braft::FileSystemAdaptor> fs;
#endif
  options = learner_directory.Options(learner_app);
  if (registered) {
    std::filesystem::create_directory(learner_directory.Path() / "log");
    std::filesystem::create_directory(learner_directory.Path() / "raft_meta");
    const auto directory = (learner_directory.Path() / "snapshot").string();
    options.snapshot_uri = "catchup-snapshot://" + directory;
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_SYSTEM)
    if (scenario == SnapshotCatchUp::kFileSystem || scenario == SnapshotCatchUp::kSyncFailure) {
      custom_fs = new SnapshotFileSystem(scenario == SnapshotCatchUp::kSyncFailure);
      fs = custom_fs.get();
      options.snapshot_file_system_adaptor = &fs;
      options.snapshot_uri = "catchup-snapshot://fs|" + directory;
    }
#endif
  } else {
    options.snapshot_uri = learner_directory.SnapshotUri();
  }

  options.snapshot_interval_s = 0;
  options.snapshot_throttle = &receive_policy;
  options.election_timeout_ms = kElectionMs;
  assert(learner.init(options) == 0);
  send_policy = nullptr;
  receive_policy = nullptr;
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_SYSTEM)
  fs = nullptr;
#endif

  Done added;
  leader.add_peer(learner_server.peer(), &added);
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_SYSTEM)
  if (scenario == SnapshotCatchUp::kSyncFailure) {
    learner_app.WaitForFailure(braft::ERROR_TYPE_LOG, EIO);
    learner.shutdown(nullptr);
    learner.join();
    assert(learner_app.restores == 0);
    assert(custom_fs->opens == 1 && custom_fs->syncs == 1 && custom_fs->closes == 1);
    assert(std::filesystem::is_empty(learner_directory.Path() / "snapshot"));
    assert(std::filesystem::is_empty(learner_directory.Path() / "log.snapshot-stage"));

    std::error_code ec;
    auto log = quorumkit::braft::SegmentLog::Open(learner_directory.Path() / "log", {}, ec);
    assert(log && !ec && log->FirstIndex() == 1 && log->LastIndex() == 0);
    std::vector<braft::PeerId> voters;
    assert(leader.list_peers(&voters).ok() && voters == std::vector{leader_server.peer()});
    leader.shutdown(nullptr);
    leader.join();
    assert(added.Result() == braft::ENODESHUTDOWN);
    return;
  }
#endif
  if (stop_sender) {
    assert(registered_sender && entered.wait_for(kWait) == std::future_status::ready);
    leader.shutdown(nullptr);
    leader.join();
    std::unique_ptr<braft::SnapshotStorage> reopened(braft::SnapshotStorage::create(leader_directory.SnapshotUri()));
    assert(reopened);
    const auto opened = reopened->init();
    finish_restore.set_value();
    learner.shutdown(nullptr);
    learner.join();
    assert(opened == 0 && "snapshot reader still owns the stopped sender's store");
    assert(added.Result() == braft::ENODESHUTDOWN);
    return;
  }

  const auto check = [&](const char* step, int error) {
    if (error == 0) {
      return;
    }

    braft::NodeStatus primary;
    braft::NodeStatus replica;
    leader.get_status(&primary);
    learner.get_status(&replica);
    std::cerr << step << " failed: " << error << ", leader " << primary.peer_id << " term " << primary.term << " state "
              << primary.state << " tip " << primary.last_index << ", learner " << replica.peer_id << " term "
              << replica.term << " tip " << replica.last_index << ", restores " << learner_app.restores.load()
              << ", registered " << registered << ", send attempts " << send->attempts << ", receive attempts "
              << receive->attempts << ", receive reservations " << receive->reservations << '\n';
    std::abort();
  };

  check("Snapshot catch-up", added.Result());
  learner_app.WaitForDataAndVoters({checkpoint, "suffix"}, 2);
  assert(learner_app.restores == 1);
  assert(learner_app.RestoredVoters() == std::vector{leader_server.peer()});
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_SYSTEM)
  assert(!custom_fs || (custom_fs->opens == 1 && custom_fs->syncs == 1 && custom_fs->closes == 1));
#endif
  for (const auto* throttle : {send.get(), receive.get()}) {
    assert(throttle->attempts >= 2 && throttle->active == 0);
  }
  assert(receive->reservations >= 2 && send->reservations >= 2);

  check("Write after snapshot", Submit(leader, "following"));
  learner_app.WaitForDataAndVoters({checkpoint, "suffix", "following"}, 2);
#if defined(QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE) && defined(QUORUMKIT_BRAFT_FILE_READER)
  if (send_fs) {
    leader.shutdown(nullptr);
    leader.join();
    if (send_fs->images_opened == 0 || send_fs->images_opened != send_fs->images_closed || send_fs->read_opens == 0 ||
        send_fs->read_opens != send_fs->closes || send_fs->reads <= 1) {
      std::cerr << "Snapshot export left " << send_fs->images_opened << " open and " << send_fs->images_closed
                << " closed images, " << send_fs->read_opens << " opens, " << send_fs->closes << " closes and "
                << send_fs->reads << " reads\n";
      std::abort();
    }
  }
#endif
}
#endif

}  // namespace legacy_test
