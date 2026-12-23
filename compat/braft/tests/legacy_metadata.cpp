#include "legacy_fixture.hpp"

namespace legacy_test {

struct MetaDisk {
  int64_t term = 1;
  braft::PeerId vote;
  std::string_view key = "custom-meta_7";
  bool fail_load = false;
  bool fail_save = false;
  bool fail_remove = false;
  unsigned opens = 0;
  unsigned closes = 0;
  unsigned removals = 0;
};

class TestMetaStorage final : public braft::RaftMetaStorage {
 public:
  explicit TestMetaStorage(MetaDisk& disk) : disk_(disk) {}
  ~TestMetaStorage() override { ++disk_.closes; }

  butil::Status init() override { return {}; }

  butil::Status set_term_and_votedfor(int64_t term, const braft::PeerId& peer,
                                      const braft::VersionedGroupId& key) override {
    assert(key == disk_.key);
    if (disk_.fail_save) {
      return {EIO, "Could not sync term and vote"};
    }

    disk_.term = term;
    disk_.vote = peer;
    return {};
  }

  butil::Status get_term_and_votedfor(int64_t* term, braft::PeerId* peer, const braft::VersionedGroupId& key) override {
    assert(key == disk_.key);
    if (disk_.fail_load) {
      return {EIO, "Could not read term and vote"};
    }

    *term = disk_.term;
    *peer = disk_.vote;
    return {};
  }

  braft::RaftMetaStorage* new_instance(const std::string& parameter) const override {
    if (parameter != "test-metadata") {
      return nullptr;
    }

    ++disk_.opens;
    return new TestMetaStorage(disk_);
  }

  butil::Status gc_instance(const std::string& parameter, const braft::VersionedGroupId& key) const override {
    assert(parameter == "test-metadata" && key == disk_.key && disk_.opens == disk_.closes);
    ++disk_.removals;
    if (disk_.fail_remove) {
      return {EIO, "Could not remove term and vote"};
    }

    disk_.term = 1;
    disk_.vote = {};
    return {};
  }

 private:
  MetaDisk& disk_;
};

void CreateLocalMetadata() {
  DataDirectory data;
  const auto path = data.Path() / "metadata";
  const auto uri = "local://" + path.string();
  const braft::PeerId peer("127.0.0.1:8200:7");
  std::unique_ptr<braft::RaftMetaStorage> store(braft::RaftMetaStorage::create(uri));
  assert(store && !std::filesystem::exists(path));

  int64_t term = 0;
  braft::PeerId voted_for;
  assert(store->get_term_and_votedfor(&term, &voted_for, "group_0").error_code() == EINVAL);
  assert(store->init().ok());
  assert(store->init().ok());
  assert(store->get_term_and_votedfor(&term, &voted_for, "group_0").ok());
  assert(term == 1 && voted_for.is_empty());
  assert(store->set_term_and_votedfor(8, peer, "group_0").ok());
  assert(store->get_term_and_votedfor(&term, &voted_for, "group_7").ok());
  assert(term == 8 && voted_for == peer);

  quorumkit::braft::HardState disk;
  assert(!quorumkit::braft::LoadHardState(path, disk));
  assert(disk.term == 8 && disk.voted_for == peer.to_string());

  std::unique_ptr<braft::RaftMetaStorage> reopened(store->new_instance(path.string()));
  assert(reopened && !reopened->init().ok());
  assert(!braft::RaftMetaStorage::destroy(uri, "group_0").ok());
  store.reset();

  assert(reopened->init().ok());
  assert(reopened->get_term_and_votedfor(&term, &voted_for, "group_0").ok());
  assert(term == 8 && voted_for == peer);

  const auto blocked = path / "raft_meta.quorumkit.tmp";
  assert(std::filesystem::create_directory(blocked));
  assert(!reopened->set_term_and_votedfor(9, {}, "group_0").ok());
  assert(!reopened->get_term_and_votedfor(&term, &voted_for, "group_0").ok());
  assert(!reopened->init().ok());
  reopened.reset();
  assert(std::filesystem::remove(blocked));

  reopened.reset(braft::RaftMetaStorage::create(uri));
  assert(reopened && reopened->init().ok());
  assert(reopened->get_term_and_votedfor(&term, &voted_for, "group_0").ok());
  assert(term == 8 && voted_for == peer);
  assert(reopened->set_term_and_votedfor(9, {}, "group_0").ok());
  assert(!quorumkit::braft::LoadHardState(path, disk));
  assert(disk.term == 9 && !disk.voted_for);
  reopened.reset();

  std::ofstream(path / "CURRENT") << "MANIFEST-000001\n";
  assert(!braft::RaftMetaStorage::destroy(uri, "group_0").ok());
  assert(std::filesystem::exists(path / "CURRENT"));
  assert(std::filesystem::remove(path / "CURRENT"));
  assert(braft::RaftMetaStorage::destroy(uri, "group_0").ok());
  assert(!std::filesystem::exists(path));
  assert(braft::RaftMetaStorage::destroy(uri, "group_0").ok());
  assert(!braft::RaftMetaStorage::create("local://"));
}

void CreateRegisteredMetadata() {
  static MetaDisk disk;
  static const TestMetaStorage extension(disk);
  braft::meta_storage_extension()->RegisterOrDie("factory-meta", &extension);

  const std::string uri = " factory-meta ://test- metadata";
  std::unique_ptr<braft::RaftMetaStorage> store(braft::RaftMetaStorage::create(uri));
  assert(store && disk.opens == 1 && disk.closes == 0);
  assert(store->init().ok());
  assert(store->set_term_and_votedfor(6, {}, "custom-meta_7").ok());
  store.reset();
  assert(disk.closes == 1);

  disk.fail_remove = true;
  assert(braft::RaftMetaStorage::destroy(uri, "custom-meta_7").error_code() == EIO);
  assert(disk.term == 6 && disk.removals == 1);
  disk.fail_remove = false;
  assert(braft::RaftMetaStorage::destroy(uri, "custom-meta_7").ok());
  assert(disk.term == 1 && disk.removals == 2);

  assert(!braft::RaftMetaStorage::create("factory-meta://rejected"));
  assert(!braft::RaftMetaStorage::create("no-such-meta://disk"));
  assert(braft::RaftMetaStorage::destroy("no-such-meta://disk", "custom-meta_7").error_code() == EINVAL);
}

void OpenRegisteredMetadata() {
  DataDirectory directory;
  Server server;
  static MetaDisk disk;
  static const TestMetaStorage extension(disk);
  braft::meta_storage_extension()->RegisterOrDie("test-meta", &extension);

  const auto options = [&](App& app) {
    auto result = directory.Options(app);
    result.initial_conf.add_peer(server.peer());
    result.raft_meta_uri = "test-meta://test- metadata";
    return result;
  };

  {
    App app;
    braft::Node node("custom-meta", server.peer());
    assert(node.init(options(app)) == ENOENT && disk.opens == 0);
  }

  std::filesystem::create_directory(directory.Path() / "log");
#ifdef QUORUMKIT_BRAFT_GC
  std::filesystem::create_directory(directory.Path() / "snapshot");
  const braft::GCOptions gc{.vgid = "custom-meta_7",
                            .log_uri = "local://" + (directory.Path() / "log").string(),
                            .raft_meta_uri = "test-meta://test- metadata",
                            .snapshot_uri = directory.SnapshotUri()};
#endif
  {
    App app;
    braft::Node node("custom-meta", server.peer());
    auto invalid = options(app);
    invalid.raft_meta_uri = "test-meta://unknown";
    assert(node.init(invalid) == ENOENT && disk.opens == 0);
  }

  int64_t term;
  {
    App app;
    braft::Node node("custom-meta", server.peer());
    assert(node.init(options(app)) == 0);
    term = app.WaitForLeader();
    assert(Submit(node, "original") == 0);

#ifdef QUORUMKIT_BRAFT_GC
    assert(braft::gc_raft_data(gc) == -1 && (errno == EAGAIN || errno == EWOULDBLOCK));
    assert(disk.removals == 0);
#endif

    App other;
    braft::Node same_route("custom-meta", server.peer());
    assert(same_route.init(options(other)) == EADDRINUSE);

    braft::Node same_store("other-meta", server.peer());
    const auto rc = same_store.init(options(other));
    assert(rc == EAGAIN || rc == EWOULDBLOCK);
    assert(disk.opens == 1);
  }
  assert(disk.closes == 1 && disk.term == term && disk.vote == server.peer());

  disk.fail_save = true;
  {
    App app;
    braft::Node node("custom-meta", server.peer());
    assert(node.init(options(app)) == 0);
    app.WaitForFailure(braft::ERROR_TYPE_LOG, EIO);
    assert(!node.is_leader());
  }
  assert(disk.closes == 2 && disk.term == term && disk.vote == server.peer());

  disk.fail_save = false;
  {
    App app;
    braft::Node node("custom-meta", server.peer());
    assert(node.init(options(app)) == 0 && app.WaitForLeader() > term);
    braft::UserLog log;
    assert(node.read_committed_user_log(1, &log).ok() && log.log_data().to_string() == "original");
  }
  assert(disk.opens == 3 && disk.closes == 3);
  assert(!std::filesystem::exists(directory.Path() / "raft_meta"));
#ifdef QUORUMKIT_BRAFT_GC
  disk.fail_remove = true;
  assert(braft::gc_raft_data(gc) == -1 && errno == EIO);
  assert(!std::filesystem::exists(directory.Path() / "log"));
  assert(!std::filesystem::exists(directory.Path() / "snapshot"));
  assert(disk.removals == 1 && disk.term > term && disk.vote == server.peer());

  disk.fail_remove = false;
  assert(braft::gc_raft_data(gc) == 0);
  assert(disk.removals == 2 && disk.term == 1 && disk.vote.is_empty());
#endif
}

#ifdef QUORUMKIT_BRAFT_MERGED_META
void CreateMergedMetadata() {
  DataDirectory data;
  const auto path = data.Path() / "merged";
  const auto uri = "local-merged://" + path.string();
  const braft::PeerId peer("127.0.0.1:8210:7");
  const auto open = [&] { return std::unique_ptr<braft::RaftMetaStorage>(braft::RaftMetaStorage::create(uri)); };
  auto store = open();
  assert(store && !std::filesystem::exists(path));
  assert(store->init().ok());
  assert(std::filesystem::exists(path / "CURRENT"));

  int64_t term = 0;
  braft::PeerId vote;
  assert(store->get_term_and_votedfor(&term, &vote, "first_7").ok());
  assert(term == 1 && vote.is_empty());
  assert(store->set_term_and_votedfor(8, peer, "first_7").ok());
  assert(store->get_term_and_votedfor(&term, &vote, "second_7").ok());
  assert(term == 1 && vote.is_empty());
  assert(store->set_term_and_votedfor(9, {}, "second_7").ok());

  auto reopened = open();
  assert(reopened && reopened->init().ok());
  assert(!reopened->get_term_and_votedfor(&term, &vote, "first_7").ok());
  assert(!braft::RaftMetaStorage::destroy(uri, "first_7").ok());
  store.reset();

  assert(reopened->get_term_and_votedfor(&term, &vote, "first_7").ok());
  assert(term == 8 && vote == peer);
  reopened.reset();

  auto other = open();
  assert(other && other->init().ok());
  assert(other->get_term_and_votedfor(&term, &vote, "second_7").ok());
  assert(term == 9 && vote.is_empty());
  assert(braft::RaftMetaStorage::destroy(uri, "first_7").ok());
  assert(braft::RaftMetaStorage::destroy(uri, "first_7").ok());
  assert(other->get_term_and_votedfor(&term, &vote, "first_7").ok());
  assert(term == 1 && vote.is_empty());
  assert(other->get_term_and_votedfor(&term, &vote, "second_7").ok());
  assert(term == 9 && vote.is_empty());
}

void CreateMixedMetadata() {
  DataDirectory data;
  const auto path = data.Path() / "flat";
  const auto db = data.Path() / "merged";
  const auto flat_uri = "local://" + path.string();
  const auto merged_uri = "local-merged://" + db.string();
  const auto mixed_uri = "local-mixed://merged_path=" + db.string() + "&&single_path=" + path.string();
  const auto open = [](const std::string& uri) {
    auto store = std::unique_ptr<braft::RaftMetaStorage>(braft::RaftMetaStorage::create(uri));
    assert(store && store->init().ok());
    return store;
  };

  const braft::PeerId first("127.0.0.1:8210:7");
  const braft::PeerId second("127.0.0.1:8211:7");
  auto flat = open(flat_uri);
  assert(flat->set_term_and_votedfor(7, first, "group_7").ok());
  flat.reset();

  auto mixed = open(mixed_uri);
  int64_t term = 0;
  braft::PeerId vote;
  assert(mixed->get_term_and_votedfor(&term, &vote, "group_7").ok());
  assert(term == 7 && vote == first);
  assert(mixed->set_term_and_votedfor(8, second, "group_7").ok());
  assert(!braft::RaftMetaStorage::destroy(mixed_uri, "group_7").ok());
  mixed.reset();

  auto merged = open(merged_uri);
  assert(merged->get_term_and_votedfor(&term, &vote, "group_7").ok());
  assert(term == 8 && vote == second);
  assert(merged->set_term_and_votedfor(8, second, "other_7").ok());
  assert(merged->set_term_and_votedfor(9, first, "group_7").ok());
  assert(!braft::RaftMetaStorage::destroy(mixed_uri, "group_7").ok());
  assert(std::filesystem::exists(path / "raft_meta"));

  mixed = open(mixed_uri);
  assert(!mixed->set_term_and_votedfor(10, second, "group_7").ok());
  mixed.reset();
  flat = open(flat_uri);
  assert(flat->get_term_and_votedfor(&term, &vote, "group_7").ok());
  assert(term == 8 && vote == second);
  flat.reset();
  merged.reset();

  mixed = open(mixed_uri);
  assert(mixed->get_term_and_votedfor(&term, &vote, "group_7").ok());
  assert(term == 9 && vote == first);
  mixed.reset();

  flat = open(flat_uri);
  assert(flat->get_term_and_votedfor(&term, &vote, "group_7").ok());
  assert(term == 9 && vote == first);
  assert(flat->set_term_and_votedfor(9, {}, "group_7").ok());
  flat.reset();

  mixed = open(mixed_uri);
  assert(mixed->get_term_and_votedfor(&term, &vote, "group_7").ok());
  assert(term == 9 && vote == first);
  const auto blocked = path / "raft_meta.quorumkit.tmp";
  assert(std::filesystem::create_directory(blocked));
  assert(!mixed->set_term_and_votedfor(10, second, "group_7").ok());
  assert(!mixed->get_term_and_votedfor(&term, &vote, "group_7").ok());
  mixed.reset();
  assert(std::filesystem::remove(blocked));

  merged = open(merged_uri);
  assert(merged->get_term_and_votedfor(&term, &vote, "group_7").ok());
  assert(term == 9 && vote == first);
  merged.reset();

  flat = open(flat_uri);
  assert(flat->get_term_and_votedfor(&term, &vote, "group_7").ok());
  assert(term == 9 && vote == first);
  assert(flat->set_term_and_votedfor(9, second, "group_7").ok());
  flat.reset();

  mixed = open(mixed_uri);
  assert(mixed->get_term_and_votedfor(&term, &vote, "group_7").error_code() == EILSEQ);
  assert(!mixed->set_term_and_votedfor(9, second, "group_7").ok());
  mixed.reset();

  const auto alias = "local-mixed://merged_path=" + db.string() + "&&single_path=" + db.string();
  std::unique_ptr<braft::RaftMetaStorage> invalid(braft::RaftMetaStorage::create(alias));
  assert(invalid && !invalid->init().ok() && !braft::RaftMetaStorage::destroy(alias, "group_7").ok());

  assert(braft::RaftMetaStorage::destroy(mixed_uri, "group_7").ok());
  assert(braft::RaftMetaStorage::destroy(mixed_uri, "group_7").ok());
  assert(!std::filesystem::exists(path));
  merged = open(merged_uri);
  assert(merged->get_term_and_votedfor(&term, &vote, "group_7").ok());
  assert(term == 1 && vote.is_empty());
  assert(merged->get_term_and_votedfor(&term, &vote, "other_7").ok());
  assert(term == 8 && vote == second);
}

void OpenMergedMetadata() {
  DataDirectory store;
  Server server;
  const auto metadata = store.Path() / "metadata";
  const auto flat = store.Path() / "flat";
  std::filesystem::create_directory(metadata);
  std::filesystem::create_directory(flat);
  const auto open = [&](App& app, braft::Node& node, std::string_view log, bool mixed) {
    const auto records = store.Path() / log;
    std::filesystem::create_directory(records);
    auto options = store.Options(app);
    options.log_uri = "local://" + records.string();
    options.raft_meta_uri = mixed ? "local-mixed://merged_path=" + metadata.string() + "&&single_path=" + flat.string()
                                  : "local-merged://" + metadata.string();
    options.initial_conf.add_peer(server.peer());
    return node.init(options);
  };

  App other;
  braft::Node other_node("other", server.peer());
  int64_t term;
  {
    App app;
    braft::Node node("merged", server.peer());
    assert(open(app, node, "first", true) == 0);
    assert(open(other, other_node, "second", false) == 0);
    term = app.WaitForLeader();
    (void)other.WaitForLeader();
    assert(Submit(node, "first") == 0);
    assert(Submit(other_node, "other") == 0);
  }

  App recovered;
  braft::Node reopened("merged", server.peer());
  assert(open(recovered, reopened, "first", true) == 0);
  assert(recovered.WaitForLeader() > term);
  braft::UserLog log;
  assert(reopened.read_committed_user_log(1, &log).ok());
  assert(log.log_data().to_string() == "first");
}

#ifdef QUORUMKIT_BRAFT_GC
void RemoveMergedMetadata(bool mixed) {
  DataDirectory store;
  Server server;
  const auto db = store.Path() / "shared";
  const auto flat = store.Path() / "flat";
  const auto records = store.Path() / "first";
  const auto other_records = store.Path() / "other";
  for (const auto& path : {db, flat, records, other_records}) {
    assert(std::filesystem::create_directory(path));
  }

  App app;
  App other_app;
  auto options = store.Options(app);
  options.initial_conf.add_peer(server.peer());
  options.log_uri = "local://" + records.string();
  options.raft_meta_uri = mixed ? "local-mixed://merged_path=" + db.string() + "&&single_path=" + flat.string()
                                : "local-merged://" + db.string();
  auto other_options = options;
  other_options.fsm = &other_app;
  other_options.log_uri = "local://" + other_records.string();
  other_options.raft_meta_uri = "local-merged://" + db.string();

  braft::Node node("remove", server.peer());
  braft::Node other("keep", server.peer());
  assert(node.init(options) == 0 && other.init(other_options) == 0);
  const auto term = app.WaitForLeader();
  assert(other_app.WaitForLeader() == term);
  assert(Submit(node, "discard") == 0 && Submit(other, "keep") == 0);

  const braft::GCOptions gc{
      .vgid = "remove_7", .log_uri = options.log_uri, .raft_meta_uri = options.raft_meta_uri, .snapshot_uri = {}};
  auto row_only = gc;
  row_only.log_uri = "local://" + (store.Path() / "absent").string();
  row_only.raft_meta_uri = other_options.raft_meta_uri;
  assert(braft::gc_raft_data(row_only) == -1 && errno == EBUSY);
  assert(braft::gc_raft_data(gc) == -1);

  node.shutdown(nullptr);
  node.join();
  const auto empty = store.Path() / "empty";
  assert(std::filesystem::create_directory(empty));
  auto wrong_db = gc;
  wrong_db.raft_meta_uri = "local-merged://" + empty.string();
  assert(braft::gc_raft_data(wrong_db) == -1 && errno == ENOENT);
  assert(std::filesystem::is_empty(empty) && std::filesystem::exists(records));

  assert(braft::gc_raft_data(gc) == 0);
  assert(!std::filesystem::exists(records));
  assert(std::filesystem::exists(flat) == !mixed);
  assert(std::filesystem::is_regular_file(db / "CURRENT"));
  assert(braft::gc_raft_data(gc) == 0);
  assert(Submit(other, "still open") == 0);

  assert(std::filesystem::create_directory(records));
  if (mixed) {
    assert(std::filesystem::create_directory(flat));
  }

  App fresh;
  options.fsm = &fresh;
  braft::Node reopened("remove", server.peer());
  assert(reopened.init(options) == 0);
  assert(fresh.WaitForLeader() == term);
  assert(Submit(reopened, "fresh") == 0);
  braft::UserLog log;
  assert(reopened.read_committed_user_log(1, &log).ok());
  assert(log.log_data().to_string() == "fresh");

  other.shutdown(nullptr);
  other.join();
  App recovered;
  other_options.fsm = &recovered;
  braft::Node kept("keep", server.peer());
  assert(kept.init(other_options) == 0);
  assert(recovered.WaitForLeader() > term);
  assert(kept.read_committed_user_log(1, &log).ok());
  assert(log.log_data().to_string() == "keep");
  assert(kept.read_committed_user_log(3, &log).ok());
  assert(log.log_data().to_string() == "still open");
}
#endif
#endif

void BootstrapRegisteredMetadata(int64_t snapshot_index) {
  static MetaDisk disk;
  static const TestMetaStorage extension(disk);
  static const int registered = braft::meta_storage_extension()->RegisterOrDie("bootstrap-meta", &extension);
  (void)registered;

  DataDirectory directory;
  const auto log_path = directory.Path() / "log";
  std::filesystem::create_directory(log_path);
  if (snapshot_index != 0) {
    std::filesystem::create_directory(directory.Path() / "snapshot");
  }

  const braft::PeerId peer("127.0.0.1:8401:7");
  App seed({"checkpoint"});
  auto options = OptionsForBootstrap(directory.Path(), peer, seed, snapshot_index);
  options.raft_meta_uri = "bootstrap-meta://test-metadata";
  disk = {.term = 0, .vote = {}, .key = "_0", .fail_load = true};

  assert(braft::bootstrap(options) == -1 && seed.closed == 0);
  assert(disk.opens == 1 && disk.closes == 1 && disk.term == 0);

  // Stock bootstrap writes term one for a zero row and asks the caller
  // to reopen. A failed write must leave both the row and the log alone.
  disk.fail_load = false;
  disk.fail_save = true;
  assert(braft::bootstrap(options) == -1 && seed.closed == 0);
  assert(disk.term == 0);

  disk.fail_save = false;
  assert(braft::bootstrap(options) == -1 && seed.closed == 0);
  assert(disk.term == 1 && disk.vote.is_empty());
  assert(disk.opens == 3 && disk.closes == 3);
  {
    std::error_code error;
    auto log = quorumkit::braft::SegmentLog::Open(log_path, {}, error);
    assert(log && !error && log->FirstIndex() == 1 && log->LastIndex() == 0);
  }

  disk.term = 6;
  disk.vote = peer;
  assert(braft::bootstrap(options) == 0 && seed.closed == 1);
  assert(disk.term == 6 && disk.vote == peer && disk.opens == 4 && disk.closes == 4);
  assert(!std::filesystem::exists(directory.Path() / "raft_meta"));
  assert(braft::bootstrap(options) == -1 && seed.closed == 1 && disk.opens == 4);

  std::error_code error;
  auto log = quorumkit::braft::SegmentLog::Open(log_path, {}, error);
  const auto index = snapshot_index + 1;
  assert(log && !error && log->FirstIndex() == index && log->LastIndex() == index);
  assert(log->Term(index) == 6 && log->Type(index) == quorumkit::braft::EntryType::kConfiguration);
}

#ifdef QUORUMKIT_BRAFT_MERGED_META
void BootstrapSharedMetadata() {
  const braft::PeerId peer("127.0.0.1:8401:7");
  for (bool mixed : {false, true}) {
    for (const auto seed_term : {std::optional<int64_t>{}, std::optional<int64_t>{0}, std::optional<int64_t>{6}}) {
      DataDirectory directory;
      const auto log_path = directory.Path() / "log";
      const auto flat = directory.Path() / "raft_meta";
      const auto db = directory.Path() / "merged";
      std::filesystem::create_directory(log_path);
      std::filesystem::create_directory(flat);
      std::filesystem::create_directory(db);

      const auto merged_uri = "local-merged://" + db.string();
      const auto uri =
          mixed ? "local-mixed://merged_path=" + db.string() + "&&single_path=" + flat.string() : merged_uri;
      {
        std::unique_ptr<braft::RaftMetaStorage> metadata(braft::RaftMetaStorage::create(merged_uri));
        assert(metadata && metadata->init().ok());
        assert(metadata->set_term_and_votedfor(8, peer, "other_7").ok());
      }

      if (seed_term) {
        std::unique_ptr<braft::RaftMetaStorage> metadata(braft::RaftMetaStorage::create(uri));
        assert(metadata && metadata->init().ok());
        assert(metadata->set_term_and_votedfor(*seed_term, peer, "_0").ok());
      }

      App seed;
      auto options = OptionsForBootstrap(directory.Path(), peer, seed, 0);
      options.raft_meta_uri = uri;
      if (seed_term == 0) {
        assert(braft::bootstrap(options) == -1 && seed.closed == 0);
        std::error_code error;
        auto empty = quorumkit::braft::SegmentLog::Open(log_path, {}, error);
        assert(empty && !error && empty->FirstIndex() == 1 && empty->LastIndex() == 0);
      }

      assert(braft::bootstrap(options) == 0 && seed.closed == 1);
      const int64_t initial_term = seed_term == 6 ? 6 : 1;
      const auto vote = seed_term == 6 ? peer : braft::PeerId{};
      std::unique_ptr<braft::RaftMetaStorage> reopened(braft::RaftMetaStorage::create(merged_uri));
      assert(reopened && reopened->init().ok());
      int64_t term = -1;
      braft::PeerId voted_for;
      assert(reopened->get_term_and_votedfor(&term, &voted_for, "_0").ok() && term == initial_term &&
             voted_for == vote);
      assert(reopened->get_term_and_votedfor(&term, &voted_for, "other_7").ok() && term == 8 && voted_for == peer);
      if (mixed) {
        quorumkit::braft::HardState state;
        assert(!quorumkit::braft::LoadHardState(flat, state) && state.term == initial_term);
        assert(state.voted_for == (vote.is_empty() ? std::nullopt : std::optional{vote.to_string()}));
      }

      std::error_code error;
      auto log = quorumkit::braft::SegmentLog::Open(log_path, {}, error);
      assert(log && !error && log->FirstIndex() == 1 && log->LastIndex() == 1);
      assert(log->Term(1) == initial_term && log->Type(1) == quorumkit::braft::EntryType::kConfiguration);
    }
  }
}
#endif

}  // namespace legacy_test
