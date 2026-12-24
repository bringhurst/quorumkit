#include <fcntl.h>

#include <cerrno>
#include <map>
#include <mutex>
#include <utility>

#include "../storage/file.hpp"
#include "../merged_hard_state.hpp"
#include "local_path.hpp"
#include "meta_storage.hpp"
#include "peer_id.hpp"

namespace quorumkit::braft::legacy {
namespace {

namespace fs = std::filesystem;

class MergedMetadata final : public ::braft::RaftMetaStorage {
 public:
  explicit MergedMetadata(fs::path path) : path_(std::move(path)) {}

  butil::Status init() override {
    std::scoped_lock lock(mutex_);
    if (store_) {
      return Ready();
    }

    std::error_code ec;
    fs::create_directories(path_, ec);
    if (ec) {
      return {ec.value(), "Cannot create metadata database directory"};
    }

    auto store = detail::OpenMergedStore(path_, ec);
    if (!store) {
      return {ec.value(), "Cannot open metadata database"};
    }

    detail::File parent(
        open(path_.has_parent_path() ? path_.parent_path().c_str() : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (parent.Get() < 0) {
      return {errno, "Cannot open metadata parent"};
    }

    if ((ec = detail::SyncDirectory(parent.Get()))) {
      return {ec.value(), "Cannot sync metadata parent"};
    }

    store_ = std::move(store);
    return {};
  }

  butil::Status set_term_and_votedfor(int64_t term, const ::braft::PeerId& vote,
                                      const ::braft::VersionedGroupId& key) override {
    std::scoped_lock lock(mutex_);
    auto status = Ready();
    if (!status.ok()) {
      return status;
    }

    if (term < 0) {
      return {EINVAL, "Negative term"};
    }

    std::error_code ec;
    auto* row = OpenRow(key, ec);
    if (!row) {
      return {ec.value(), "Cannot open metadata row"};
    }

    auto text = vote.is_empty() ? std::nullopt : std::optional{vote.to_string()};
    return Save(*row, {.term = term, .voted_for = std::move(text)});
  }

  butil::Status get_term_and_votedfor(int64_t* term, ::braft::PeerId* vote,
                                      const ::braft::VersionedGroupId& key) override {
    std::scoped_lock lock(mutex_);
    auto status = Ready();
    if (!status.ok()) {
      return status;
    }

    std::error_code ec;
    auto* row = OpenRow(key, ec);
    if (!row) {
      return {ec.value(), "Cannot open metadata row"};
    }

    std::optional<HardState> state;
    if ((ec = row->Read(state))) {
      return {ec.value(), "Cannot read metadata row"};
    }

    if (!state) {
      state = HardState{.term = 1, .voted_for = std::nullopt};
      status = Save(*row, *state);
      if (!status.ok()) {
        return status;
      }
    }

    auto voted_for = state->voted_for ? DecodePeerId(*state->voted_for) : std::optional{::braft::PeerId{}};
    if (!voted_for) {
      return {EILSEQ, "Cannot parse stored vote"};
    }

    *term = state->term;
    *vote = *voted_for;
    return {};
  }

  ::braft::RaftMetaStorage* new_instance(const std::string& path) const override {
    const auto local = LocalPath(path, "");
    return local ? CreateMergedMetadata(*local) : nullptr;
  }

  butil::Status gc_instance(const std::string& path, const ::braft::VersionedGroupId& key) const override {
    const auto local = LocalPath(path, "");
    return local ? DestroyMergedMetadata(*local, key) : butil::Status{EINVAL, "Invalid metadata database path"};
  }

 private:
  butil::Status Ready() const {
    if (failed_) {
      return {EIO, "Metadata write failed. Reopen the store"};
    }

    return store_ ? butil::Status{} : butil::Status{EINVAL, "Metadata database is not open"};
  }

  detail::MergedHardState* OpenRow(const ::braft::VersionedGroupId& key, std::error_code& ec) {
    if (const auto found = rows_.find(key); found != rows_.end()) {
      return found->second.get();
    }

    auto row = store_->OpenRow(key, ec);
    return row ? rows_.emplace(key, std::move(row)).first->second.get() : nullptr;
  }

  butil::Status Save(detail::MergedHardState& row, const HardState& state) {
    if (auto ec = row.Save(state)) {
      failed_ = true;
      return {ec.value(), "Cannot save metadata row"};
    }

    return {};
  }

  fs::path path_;
  std::mutex mutex_;
  std::shared_ptr<detail::MergedHardStateStore> store_;
  std::map<::braft::VersionedGroupId, std::unique_ptr<detail::MergedHardState>> rows_;
  bool failed_ = false;
};

}  // namespace

::braft::RaftMetaStorage* CreateMergedMetadata(const fs::path& path) { return new MergedMetadata(path); }

butil::Status DestroyMergedMetadata(const fs::path& path, const ::braft::VersionedGroupId& key) {
  std::error_code ec;
  if (!fs::exists(path, ec)) {
    return ec ? butil::Status{ec.value(), "Cannot find metadata database"} : butil::Status{};
  }

  auto row = detail::OpenMergedHardState(path, key, ec, detail::MergedStore::kExisting);
  if (!row || (ec = row->Remove())) {
    return {ec.value(), "Cannot remove metadata row"};
  }

  return {};
}

}  // namespace quorumkit::braft::legacy
