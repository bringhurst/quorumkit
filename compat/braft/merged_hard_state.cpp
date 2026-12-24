#include "merged_hard_state.hpp"

#ifdef QUORUMKIT_BRAFT_MERGED_META
#include <fcntl.h>
#include <leveldb/db.h>
#include <sys/file.h>
#include <sys/stat.h>

#include <map>
#include <mutex>
#include <set>
#include <utility>

#include "storage/file.hpp"
#include "hard_state_codec.hpp"
#endif

namespace quorumkit::braft::detail {

#ifdef QUORUMKIT_BRAFT_MERGED_META
namespace {

std::error_code DatabaseError(const leveldb::Status& status) {
  return status.IsCorruption() ? Corruption() : std::make_error_code(std::errc::io_error);
}

bool ValidKey(const std::string& key) { return !key.empty() && key.find('\0') == std::string::npos; }

struct Store final : MergedHardStateStore, std::enable_shared_from_this<Store> {
  Store(File lock, std::unique_ptr<leveldb::DB> opened) : directory(std::move(lock)), db(std::move(opened)) {}

  std::unique_ptr<MergedHardState> OpenRow(const std::string& key, std::error_code& ec) override;

  File directory;
  std::unique_ptr<leveldb::DB> db;
  std::mutex mutex;
  std::set<std::string> keys;
};

std::shared_ptr<Store> OpenStore(const std::filesystem::path& path, MergedStore mode, std::error_code& ec) {
  ec.clear();
  File directory(open(path.c_str(), O_RDONLY | O_DIRECTORY | O_CLOEXEC | O_NOFOLLOW));
  struct stat info{};
  if (directory.Get() < 0 || fstat(directory.Get(), &info) != 0) {
    ec = SysError();
    return {};
  }

  using DirectoryId = std::pair<dev_t, ino_t>;
  static std::mutex mutex;
  static std::map<DirectoryId, std::weak_ptr<Store>> stores;
  std::scoped_lock lock(mutex);
  std::erase_if(stores, [](const auto& entry) { return entry.second.expired(); });
  const DirectoryId id{info.st_dev, info.st_ino};
  if (auto it = stores.find(id); it != stores.end()) {
    if (auto store = it->second.lock()) {
      return store;
    }
  }

  if (directory.Lock(LOCK_EX | LOCK_NB) != 0) {
    ec = SysError();
    return {};
  }

  if (fstatat(directory.Get(), "raft_meta", &info, AT_SYMLINK_NOFOLLOW) == 0) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return {};
  }

  if (errno != ENOENT) {
    ec = SysError();
    return {};
  }

  // Only an empty directory may start a database. Removal requires an
  // existing database so an empty metadata directory cannot pass validation.
  leveldb::Options options;
  if (mode == MergedStore::kCreateIfEmpty) {
    options.create_if_missing = std::filesystem::is_empty(path, ec);
    if (ec) {
      return {};
    }
  } else if (fstatat(directory.Get(), "CURRENT", &info, AT_SYMLINK_NOFOLLOW) != 0) {
    ec = SysError();
    return {};
  } else if (!S_ISREG(info.st_mode)) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return {};
  }

  options.paranoid_checks = true;
  leveldb::DB* opened = nullptr;
  if (const auto status = leveldb::DB::Open(options, path.string(), &opened); !status.ok()) {
    ec = DatabaseError(status);
    return {};
  }

  std::unique_ptr<leveldb::DB> db(opened);
  ec = SyncDirectory(directory.Get());
  if (ec) {
    return {};
  }

  auto store = std::make_shared<Store>(std::move(directory), std::move(db));
  stores[id] = store;
  return store;
}

class Row final : public MergedHardState {
 public:
  Row(std::shared_ptr<Store> store, std::string key) : store_(std::move(store)), key_(std::move(key)) {}

  ~Row() override {
    std::scoped_lock lock(store_->mutex);
    store_->keys.erase(key_);
  }

  std::error_code Read(std::optional<HardState>& state) const override {
    leveldb::ReadOptions options;
    options.verify_checksums = true;
    std::string payload;
    const auto status = store_->db->Get(options, key_, &payload);
    if (status.IsNotFound()) {
      state.reset();
      return {};
    }

    if (!status.ok()) {
      return DatabaseError(status);
    }

    HardState decoded;
    if (auto ec = DecodeHardState(payload, decoded)) {
      return ec;
    }

    state = std::move(decoded);
    return {};
  }

  std::error_code Save(const HardState& state) override {
    std::string payload;
    if (auto ec = EncodeHardState(state, payload)) {
      return ec;
    }

    leveldb::WriteOptions options;
    options.sync = true;
    const auto status = store_->db->Put(options, key_, payload);
    return status.ok() ? SyncDirectory(store_->directory.Get()) : DatabaseError(status);
  }

  std::error_code Remove() override {
    leveldb::WriteOptions options;
    options.sync = true;
    const auto status = store_->db->Delete(options, key_);
    return status.ok() ? SyncDirectory(store_->directory.Get()) : DatabaseError(status);
  }

 private:
  std::shared_ptr<Store> store_;
  std::string key_;
};

std::unique_ptr<MergedHardState> Store::OpenRow(const std::string& key, std::error_code& ec) {
  if (!ValidKey(key)) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return {};
  }

  // A row can reopen while another replica still has the database open.
  // Sync the directory before using a pair from a failed write.
  std::scoped_lock lock(mutex);
  if (keys.contains(key)) {
    ec = std::make_error_code(std::errc::device_or_resource_busy);
    return {};
  }

  if ((ec = SyncDirectory(directory.Get()))) {
    return {};
  }

  keys.insert(key);
  return std::make_unique<Row>(shared_from_this(), key);
}

}  // namespace

std::shared_ptr<MergedHardStateStore> OpenMergedStore(const std::filesystem::path& directory, std::error_code& ec,
                                                      MergedStore mode) {
  return OpenStore(directory, mode, ec);
}

std::unique_ptr<MergedHardState> OpenMergedHardState(const std::filesystem::path& directory, const std::string& key,
                                                     std::error_code& ec, MergedStore mode) {
  if (!ValidKey(key)) {
    ec = std::make_error_code(std::errc::invalid_argument);
    return {};
  }

  auto store = OpenMergedStore(directory, ec, mode);
  return store ? store->OpenRow(key, ec) : nullptr;
}
#else
std::shared_ptr<MergedHardStateStore> OpenMergedStore(const std::filesystem::path&, std::error_code& ec, MergedStore) {
  ec = std::make_error_code(std::errc::not_supported);
  return {};
}

std::unique_ptr<MergedHardState> OpenMergedHardState(const std::filesystem::path&, const std::string&,
                                                     std::error_code& ec, MergedStore) {
  ec = std::make_error_code(std::errc::not_supported);
  return {};
}
#endif

}  // namespace quorumkit::braft::detail
