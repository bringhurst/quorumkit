#include "legacy_fixture.hpp"

namespace legacy_test {

#ifdef QUORUMKIT_BRAFT_LOG_ENTRIES
struct LegacyLogDisk {
  int64_t first = 1;
  std::vector<scoped_refptr<braft::LogEntry>> entries;
  std::atomic<bool> fail_append = false;
  unsigned opens = 0;
  unsigned closes = 0;
  unsigned removals = 0;
  bool fail_remove = false;
};

class TestLogStorage final : public braft::LogStorage {
 public:
  explicit TestLogStorage(LegacyLogDisk& disk) : disk_(disk) {}
  ~TestLogStorage() override { ++disk_.closes; }

  int init(braft::ConfigurationManager* history) override { return history ? 0 : EINVAL; }
  int64_t first_log_index() override { return disk_.first; }
  int64_t last_log_index() override { return disk_.first - 1 + static_cast<int64_t>(disk_.entries.size()); }

  braft::LogEntry* get_entry(int64_t index) override {
    if (index < first_log_index() || index > last_log_index()) {
      return nullptr;
    }

    auto* entry = disk_.entries.at(index - disk_.first).get();
    entry->AddRef();
    return entry;
  }

  int64_t get_term(int64_t index) override {
    return index < first_log_index() || index > last_log_index() ? 0 : disk_.entries.at(index - disk_.first)->id.term;
  }

  int append_entry(const braft::LogEntry*) override { return ENOTSUP; }

  int append_entries(const std::vector<braft::LogEntry*>& entries, braft::IOMetric*) override {
    if (disk_.fail_append) {
      return 0;
    }

    for (auto* entry : entries) {
      assert(entry->id.index == last_log_index() + 1);
      disk_.entries.emplace_back(entry);
    }

    return static_cast<int>(entries.size());
  }

  int truncate_prefix(int64_t first) override {
    if (first > last_log_index()) {
      return reset(first);
    }

    disk_.entries.erase(disk_.entries.begin(), disk_.entries.begin() + (first - disk_.first));
    disk_.first = first;
    return 0;
  }

  int truncate_suffix(int64_t last) override {
    disk_.entries.resize(last + 1 - disk_.first);
    return 0;
  }

  int reset(int64_t first) override {
    disk_.first = first;
    disk_.entries.clear();
    return 0;
  }

  braft::LogStorage* new_instance(const std::string& parameter) const override {
    if (parameter != "test-disk") {
      return nullptr;
    }

    ++disk_.opens;
    return new TestLogStorage(disk_);
  }

  butil::Status gc_instance(const std::string& parameter) const override {
    if (parameter != "test-disk") {
      return {ENOENT, "Unknown log store"};
    }

    assert(disk_.opens == disk_.closes);
    ++disk_.removals;
    if (disk_.fail_remove) {
      return {EIO, "Could not remove log"};
    }

    disk_.first = 1;
    disk_.entries.clear();
    return {};
  }

 private:
  LegacyLogDisk& disk_;
};

void CreateLocalLog() {
  DataDirectory data;
  const auto path = data.Path() / "nested" / "log";
  const auto uri = "local://" + path.string();
  const auto create = [&] { return std::unique_ptr<braft::LogStorage>(braft::LogStorage::create(uri)); };
  auto store = create();
  assert(store && !std::filesystem::exists(path));
  braft::ConfigurationManager history;
  assert(store->init(&history) == 0);
  assert(store->first_log_index() == 1 && store->last_log_index() == 0);
  assert(!store->get_entry(1) && store->get_term(1) == 0);

  const braft::PeerId first("127.0.0.1:8210:7");
  const braft::PeerId second("127.0.0.1:8211:7");
  scoped_refptr<braft::LogEntry> joint = new braft::LogEntry;
  joint->type = braft::ENTRY_TYPE_CONFIGURATION;
  joint->id = {1, 1};
  joint->peers = new std::vector<braft::PeerId>{first};
  joint->old_peers = new std::vector<braft::PeerId>{second};

  scoped_refptr<braft::LogEntry> command = new braft::LogEntry;
  command->type = braft::ENTRY_TYPE_DATA;
  command->id = {2, 2};
  assert(command->data.append("command") == 0);

  braft::IOMetric time;
  assert(store->append_entries({joint.get(), command.get()}, &time) == 2);
  assert(store->get_term(1) == 1 && store->get_term(2) == 2);
  auto* persisted = store->get_entry(2);
  assert(persisted && persisted->type == braft::ENTRY_TYPE_DATA && persisted->data.to_string() == "command");
  persisted->Release();

  auto busy = create();
  braft::ConfigurationManager recovered;
  assert(busy && busy->init(&recovered) != 0);
  assert(!braft::LogStorage::destroy(uri).ok());
  store.reset();

#ifdef QUORUMKIT_BRAFT_SEGMENT_READER
  {
    scoped_refptr<braft::Segment> open = new braft::Segment(path.string(), 1, 0);
    scoped_refptr<braft::Segment> closed = new braft::Segment(path.string(), 1, 2, 0);
    const auto open_path = path / "log_inprogress_00000000000000000001";
    const auto closed_path = path / "log_00000000000000000001_00000000000000000002";
    // The standalone reader owns no writer lease and never repairs a
    // file. Remove this second name before reopening the writable log.
    std::filesystem::create_hard_link(open_path, closed_path);
    assert(closed->load(nullptr) == 0 && closed->last_index() == 2);
    assert(!closed->get(0) && !closed->get(3));
    std::filesystem::remove(closed_path);

    const auto size = std::filesystem::file_size(open_path);
    std::ofstream(open_path, std::ios::binary | std::ios::app) << "tail";

    braft::ConfigurationManager configurations;
    assert(open->load(&configurations) == 0 && open->last_index() == 2);
    assert(std::filesystem::file_size(open_path) == size + 4);
    assert(configurations.last_configuration().old_conf.contains(second));
    auto* entry = open->get(2);
    assert(entry && entry->id.term == 2 && entry->data.to_string() == "command");
    entry->Release();
  }
#endif

  assert(busy->init(&recovered) == 0);
  braft::ConfigurationEntry configuration;
  recovered.get(2, &configuration);
  assert(configuration.id.index == 1 && configuration.conf.contains(first) && configuration.old_conf.contains(second));
  assert(busy->truncate_suffix(1) == 0);
  assert(!busy->get_entry(2) && busy->get_term(2) == 0);

  scoped_refptr<braft::LogEntry> noop = new braft::LogEntry;
  noop->type = braft::ENTRY_TYPE_NO_OP;
  noop->id = {2, 3};
  assert(busy->append_entry(noop.get()) == 0);
  assert(busy->truncate_prefix(2) == 0 && busy->first_log_index() == 2);
  assert(!busy->get_entry(1) && busy->get_term(2) == 3);
  assert(busy->reset(1) == 0);
  busy.reset();

  store = create();
  braft::ConfigurationManager empty;
  assert(store && store->init(&empty) == 0);
  assert(store->first_log_index() == 1 && store->last_log_index() == 0);
  assert(empty.last_configuration().empty());
  store.reset();
  assert(braft::LogStorage::destroy(uri).ok());
  assert(!std::filesystem::exists(path));
  assert(braft::LogStorage::destroy(uri).ok());
}

void CreateRegisteredLog() {
  static LegacyLogDisk disk;
  static const TestLogStorage extension(disk);
  braft::log_storage_extension()->RegisterOrDie("factory-log", &extension);

  const std::string uri = " factory-log ://test- disk";
  std::unique_ptr<braft::LogStorage> store(braft::LogStorage::create(uri));
  assert(store && disk.opens == 1 && disk.closes == 0);
  braft::ConfigurationManager history;
  assert(store->init(&history) == 0);
  assert(store->reset(7) == 0);
  store.reset();
  assert(disk.closes == 1);

  assert(braft::LogStorage::destroy("factory-log://other-disk").error_code() == ENOENT);
  assert(braft::LogStorage::destroy(uri).ok());
  assert(disk.first == 1 && disk.removals == 1);

  const std::string malformed = uri + '\0' + "junk";
  assert(!braft::LogStorage::create(malformed));
  assert(braft::LogStorage::destroy(malformed).error_code() == EINVAL);
}

void OpenLegacyLogStorage(bool registered) {
  DataDirectory directory;
  std::filesystem::create_directory(directory.Path() / "raft_meta");
  std::filesystem::create_directory(directory.Path() / "snapshot");
  Server server;
  LegacyLogDisk direct;
  static LegacyLogDisk external;
  static const TestLogStorage extension(external);
  auto& disk = registered ? external : direct;
  if (registered) {
    braft::log_storage_extension()->RegisterOrDie("test-store", &extension);
  }

  const auto options = [&](App& app) {
    auto result = directory.Options(app);
    result.initial_conf.add_peer(server.peer());
    result.log_uri = registered ? "test-store://test- disk" : "ignored://store";
    result.snapshot_uri = directory.SnapshotUri();
    result.snapshot_interval_s = 0;
    result.log_storage = registered ? nullptr : new TestLogStorage(disk);
    return result;
  };

#ifdef QUORUMKIT_BRAFT_GC
  const braft::GCOptions gc{.vgid = "custom-log_7",
                            .log_uri = "test-store://test- disk",
                            .raft_meta_uri = "local://" + (directory.Path() / "raft_meta").string(),
                            .snapshot_uri = directory.SnapshotUri()};
#endif
  if (registered) {
    App app;
    auto invalid = options(app);
    invalid.log_uri = "missing-store://test-disk";
    {
      braft::Node node("custom-log", server.peer());
      assert(node.init(invalid) == ENOTSUP);
    }

    invalid.log_uri = "test-store://unknown-disk";
    braft::Node node("custom-log", server.peer());
    assert(node.init(invalid) == EINVAL);
  }

  int64_t term;
  {
    App app;
    braft::Node node("custom-log", server.peer());
    assert(node.init(options(app)) == 0);
    if (registered) {
      App other;
      braft::Node same_route("custom-log", server.peer());
      assert(same_route.init(options(other)) == EADDRINUSE);

      braft::Node same_store("other-log", server.peer());
      const auto rc = same_store.init(options(other));
      assert(rc == EAGAIN || rc == EWOULDBLOCK);
      assert(disk.opens == 1);
#ifdef QUORUMKIT_BRAFT_GC
      assert(braft::gc_raft_data(gc) == -1 && (errno == EAGAIN || errno == EWOULDBLOCK));
      assert(disk.removals == 0);
#endif
    }

    term = app.WaitForLeader();
    assert(Submit(node, "original") == 0);
    disk.fail_append = true;
    assert(Submit(node, "failed") != 0);
    app.WaitForFailure(braft::ERROR_TYPE_LOG, EIO);
  }

  assert(disk.closes == 1);
  disk.fail_append = false;
  assert(!std::filesystem::exists(directory.Path() / "log"));
  {
    App app;
    braft::Node node("custom-log", server.peer());
    assert(node.init(options(app)) == 0);
    assert(app.WaitForLeader() > term);
    braft::UserLog log;
    assert(node.read_committed_user_log(1, &log).ok() && log.log_data().to_string() == "original");
    assert(Submit(node, "reopened") == 0);
    assert(node.read_committed_user_log(log.log_index() + 1, &log).ok() && log.log_data().to_string() == "reopened");

    Done saved;
    node.snapshot(&saved);
    assert(saved.Result() == 0);
    assert(node.read_committed_user_log(1, &log).error_code() == braft::ELOGDELETED);
    assert(Submit(node, "after snapshot") == 0);

    node.shutdown(nullptr);
    node.join();
    assert(disk.closes == 2);
  }

  {
    App recovered;
    braft::Node node("custom-log", server.peer());
    assert(node.init(options(recovered)) == 0 && recovered.restores == 1);
    assert(disk.opens == (registered ? 3U : 0U));
    (void)recovered.WaitForLeader();
    recovered.WaitForDataAndVoters({"original", "reopened", "after snapshot"}, 1);
  }

#ifdef QUORUMKIT_BRAFT_GC
  if (registered) {
    const auto meta = directory.Path() / "raft_meta";
    const auto snapshot = directory.Path() / "snapshot";
    disk.fail_remove = true;
    assert(braft::gc_raft_data(gc) == -1 && errno == EIO);
    assert(disk.removals == 1 && !disk.entries.empty());
    assert(std::filesystem::exists(meta / "raft_meta") && !std::filesystem::is_empty(snapshot));

    disk.fail_remove = false;
    assert(braft::gc_raft_data(gc) == 0);
    assert(disk.removals == 2 && disk.entries.empty() && disk.first == 1);
    assert(!std::filesystem::exists(meta) && !std::filesystem::exists(snapshot));
    assert(disk.opens == 3 && disk.closes == 3);
  }
#endif
}

void UseCallerOwnedLog() {
  DataDirectory directory;
  std::filesystem::create_directory(directory.Path() / "raft_meta");
  Server server;
  LegacyLogDisk disk;
  TestLogStorage store(disk);
  const auto options = [&](App& app) {
    auto result = directory.Options(app);
    result.initial_conf.add_peer(server.peer());
    result.log_storage = &store;
    result.node_owns_log_storage = false;
    return result;
  };

  disk.first = 0;
  {
    App app;
    braft::Node node("borrowed-log", server.peer());
    assert(node.init(options(app)) == EILSEQ);
  }
  assert(disk.closes == 0);
  disk.first = 1;

  {
    App app;
    braft::Node node("borrowed-log", server.peer());
    assert(node.init(options(app)) == 0);
    (void)app.WaitForLeader();
    assert(Submit(node, "caller owned") == 0);
  }
  assert(disk.closes == 0 && store.last_log_index() > 0);
}

void BootstrapRegisteredLog(int64_t snapshot_index) {
  DataDirectory directory;
  Server server;
  const bool snapshot = snapshot_index != 0;
  static LegacyLogDisk empty;
  static LegacyLogDisk compacted;
  static const TestLogStorage empty_extension(empty);
  static const TestLogStorage compacted_extension(compacted);
  auto& disk = snapshot ? compacted : empty;
  const auto* scheme = snapshot ? "checkpoint-store" : "bootstrap-store";
  braft::log_storage_extension()->RegisterOrDie(scheme, snapshot ? &compacted_extension : &empty_extension);

  App seed(snapshot ? std::vector<std::string>{"checkpoint"} : std::vector<std::string>{});
  auto bootstrap = OptionsForBootstrap(directory.Path(), server.peer(), seed, snapshot_index);
  bootstrap.log_uri = std::string(scheme) + "://test- disk";
  const auto meta = directory.Path() / "raft_meta";
  std::filesystem::create_directory(meta);
  if (snapshot) {
    std::filesystem::create_directory(directory.Path() / "snapshot");
  }

  disk.first = 5;
  assert(braft::bootstrap(bootstrap) == -1 && seed.closed == 0);
  assert(disk.first == 5 && disk.entries.empty() && disk.opens == 1 && disk.closes == 1);
  assert(std::filesystem::is_empty(meta));

  disk.first = 1;
  assert(braft::bootstrap(bootstrap) == 0 && seed.closed == 1);
  assert(disk.first == snapshot_index + 1 && disk.entries.size() == 1);
  const auto& entry = *disk.entries.front();
  assert(entry.type == braft::ENTRY_TYPE_CONFIGURATION && entry.id.index == snapshot_index + 1 && entry.id.term == 1);
  assert(entry.peers && *entry.peers == std::vector{server.peer()});
  assert(!std::filesystem::exists(directory.Path() / "log"));
  assert(braft::bootstrap(bootstrap) == -1 && seed.closed == 1 && disk.opens == 2 && disk.closes == 2);

  App recovered;
  braft::Node node("boot-custom-log", server.peer());
  auto options = directory.Options(recovered);
  options.log_uri = bootstrap.log_uri;
  options.snapshot_uri = bootstrap.snapshot_uri;
  options.snapshot_interval_s = 0;
  assert(node.init(options) == 0 && recovered.restores == int(snapshot));
  assert(recovered.WaitForLeader() > 1 && Submit(node, "new write") == 0);
  recovered.WaitForDataAndVoters(
      snapshot ? std::vector<std::string>{"checkpoint", "new write"} : std::vector<std::string>{"new write"}, 1);
}

void ReadLegacyConfigurationRecords() {
  braft::PeerId a;
  braft::PeerId b;
  assert(a.parse("127.0.0.1:5001:0") == 0 && b.parse("127.0.0.1:5002:0") == 0);

  scoped_refptr<braft::LogEntry> original = new braft::LogEntry;
  original->type = braft::ENTRY_TYPE_CONFIGURATION;
  original->peers = new std::vector<braft::PeerId>{a, b};
  original->old_peers = new std::vector<braft::PeerId>{a};
  butil::IOBuf bytes;
  assert(braft::serialize_configuration_meta(original.get(), bytes).ok());

  scoped_refptr<braft::LogEntry> joint = new braft::LogEntry;
  joint->type = braft::ENTRY_TYPE_CONFIGURATION;
  joint->id = braft::LogId(3, 2);
  assert(braft::parse_configuration_meta(bytes, joint.get()).ok());
  assert(*joint->peers == *original->peers && *joint->old_peers == *original->old_peers);
  assert(!braft::parse_configuration_meta({}, joint.get()).ok());
  assert(*joint->peers == *original->peers && *joint->old_peers == *original->old_peers);

  braft::ConfigurationManager history;
  braft::ConfigurationEntry snapshot;
  snapshot.id = braft::LogId(1, 1);
  snapshot.conf.add_peer(a);
  history.set_snapshot(snapshot);
  braft::ConfigurationEntry entry(*joint);
  assert(history.add(entry) == 0 && history.add(entry) == -1);
  assert(!history.last_configuration().stable());

  braft::ConfigurationEntry found;
  history.get(2, &found);
  assert(found.id == snapshot.id && found.stable());
  history.get(3, &found);
  assert(found.id == entry.id && found.conf.contains(b) && !found.stable());

  history.truncate_suffix(2);
  assert(history.last_configuration().id == snapshot.id);
  assert(history.add(entry) == 0);
  history.set_snapshot(entry);
  history.truncate_prefix(4);
  assert(history.last_configuration().id == entry.id);
}
#endif

}  // namespace legacy_test
