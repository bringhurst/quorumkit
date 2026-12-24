#include <cerrno>
#include <mutex>
#include <utility>

#include "../merged_hard_state.hpp"
#include "../storage/segment_storage.hpp"
#include "meta_storage.hpp"
#include "metadata_paths.hpp"

namespace quorumkit::braft::legacy {
namespace {

butil::Status CheckPaths(const MetaPaths& paths) {
  const auto ec = detail::CheckStoragePaths({.raft_meta = paths.primary, .merged_raft_meta = paths.mixed_db},
                                            detail::MissingDirectory::kAllow, {.log = true});
  return ec ? butil::Status{ec.value(), "Invalid mixed metadata directories"} : butil::Status{};
}

struct Vote {
  int64_t term = 0;
  ::braft::PeerId peer;
};

class MixedMetadata final : public ::braft::RaftMetaStorage {
 public:
  explicit MixedMetadata(MetaPaths paths) : paths_(std::move(paths)) {}

  butil::Status init() override {
    std::scoped_lock lock(mutex_);
    if (flat_) {
      return Ready();
    }

    auto status = CheckPaths(paths_);
    if (!status.ok()) {
      return status;
    }

    std::unique_ptr<::braft::RaftMetaStorage> flat(CreateFlatMetadata(paths_.primary));
    std::unique_ptr<::braft::RaftMetaStorage> merged(CreateMergedMetadata(paths_.mixed_db));
    if (auto result = flat->init(); !result.ok()) {
      return result;
    }

    if (auto result = merged->init(); !result.ok()) {
      return result;
    }

    flat_ = std::move(flat);
    merged_ = std::move(merged);
    return {};
  }

  butil::Status set_term_and_votedfor(int64_t term, const ::braft::PeerId& peer,
                                      const ::braft::VersionedGroupId& key) override {
    std::scoped_lock lock(mutex_);
    auto status = Ready();
    if (!status.ok()) {
      return status;
    }

    if (term < 0) {
      return {EINVAL, "Negative term"};
    }

    // Claim the row before changing the flat copy. Another store may own it.
    Vote unused;
    if (auto result = merged_->get_term_and_votedfor(&unused.term, &unused.peer, key); !result.ok()) {
      return result;
    }

    if (auto result = Save(*flat_, {term, peer}, key); !result.ok()) {
      return result;
    }

    return Save(*merged_, {term, peer}, key);
  }

  butil::Status get_term_and_votedfor(int64_t* term, ::braft::PeerId* peer,
                                      const ::braft::VersionedGroupId& key) override {
    std::scoped_lock lock(mutex_);
    auto status = Ready();
    if (!status.ok()) {
      return status;
    }

    Vote flat;
    if (auto result = flat_->get_term_and_votedfor(&flat.term, &flat.peer, key); !result.ok()) {
      return result;
    }

    Vote merged;
    if (auto result = merged_->get_term_and_votedfor(&merged.term, &merged.peer, key); !result.ok()) {
      return result;
    }

    const Vote* chosen = &flat;
    if (flat.term != merged.term || flat.peer != merged.peer) {
      if (flat.term == merged.term && !flat.peer.is_empty() && !merged.peer.is_empty()) {
        failed_ = true;
        return {EILSEQ, "Different votes in the same term"};
      }

      if (flat.term > merged.term || (flat.term == merged.term && !flat.peer.is_empty())) {
        status = Save(*merged_, flat, key);
      } else {
        status = Save(*flat_, merged, key);
        chosen = &merged;
      }

      if (!status.ok()) {
        return status;
      }
    }

    *term = chosen->term;
    *peer = chosen->peer;
    return {};
  }

  ::braft::RaftMetaStorage* new_instance(const std::string& parameter) const override {
    const auto paths = ParseMetaPaths("local-mixed://" + parameter);
    return paths ? CreateMixedMetadata(*paths) : nullptr;
  }

  butil::Status gc_instance(const std::string& parameter, const ::braft::VersionedGroupId& key) const override {
    const auto paths = ParseMetaPaths("local-mixed://" + parameter);
    return paths ? DestroyMixedMetadata(*paths, key) : butil::Status{EINVAL, "Invalid mixed metadata URI"};
  }

 private:
  butil::Status Ready() const {
    if (failed_) {
      return {EIO, "Mixed metadata failed. Reopen the store"};
    }

    return flat_ ? butil::Status{} : butil::Status{EINVAL, "Mixed metadata store is not open"};
  }

  butil::Status Save(::braft::RaftMetaStorage& store, const Vote& vote, const ::braft::VersionedGroupId& key) {
    auto status = store.set_term_and_votedfor(vote.term, vote.peer, key);
    failed_ = !status.ok();
    return status;
  }

  MetaPaths paths_;
  std::mutex mutex_;
  std::unique_ptr<::braft::RaftMetaStorage> flat_;
  std::unique_ptr<::braft::RaftMetaStorage> merged_;
  bool failed_ = false;
};

}  // namespace

::braft::RaftMetaStorage* CreateMixedMetadata(const MetaPaths& paths) { return new MixedMetadata(paths); }

butil::Status DestroyMixedMetadata(const MetaPaths& paths, const ::braft::VersionedGroupId& key) {
  auto status = CheckPaths(paths);
  if (!status.ok()) {
    return status;
  }

  std::error_code ec;
  const bool exists = std::filesystem::exists(paths.mixed_db, ec);
  std::unique_ptr<detail::MergedHardState> row;
  if (exists) {
    row = detail::OpenMergedHardState(paths.mixed_db, key, ec, detail::MergedStore::kExisting);
  }

  if (ec) {
    return {ec.value(), "Cannot open metadata row for removal"};
  }

  status = DestroyFlatMetadata(paths.primary);
  if (!status.ok()) {
    return status;
  }

  if (row && (ec = row->Remove())) {
    return {ec.value(), "Cannot remove metadata row"};
  }

  return {};
}

}  // namespace quorumkit::braft::legacy
