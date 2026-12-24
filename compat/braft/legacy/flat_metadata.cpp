#include <fcntl.h>

#include <cerrno>
#include <utility>
#include <vector>

#include "../hard_state_codec.hpp"
#include "../storage/segment_storage.hpp"
#include "local_path.hpp"
#include "meta_storage.hpp"
#include "peer_id.hpp"

namespace quorumkit::braft::legacy {
namespace {

namespace fs = std::filesystem;

constexpr int kDirectory = O_RDONLY | O_DIRECTORY | O_CLOEXEC;

detail::File OpenParent(const fs::path& path) {
  return detail::File(open(path.has_parent_path() ? path.parent_path().c_str() : ".", kDirectory));
}

class FlatMetadata final : public ::braft::RaftMetaStorage {
 public:
  explicit FlatMetadata(fs::path path) : path_(std::move(path)) {}

  butil::Status init() override {
    if (!locks_.empty()) {
      return Ready();
    }

    std::error_code ec;
    fs::create_directories(path_, ec);
    if (ec) {
      return {ec.value(), "Cannot create metadata directory"};
    }

    std::vector<detail::File> locks;
    if ((ec = detail::LockDirectory(path_, locks)) || (ec = detail::CheckFlatMetadata(path_))) {
      return {ec.value(), "Cannot lock flat metadata directory"};
    }

    std::optional<HardState> stored;
    if ((ec = detail::ReadHardStateFile(path_, stored))) {
      return {ec.value(), "Cannot load term and vote"};
    }

    auto vote = stored && stored->voted_for ? DecodePeerId(*stored->voted_for) : std::optional{::braft::PeerId{}};
    if (!vote) {
      return {EILSEQ, "Cannot parse stored vote"};
    }

    auto parent = OpenParent(path_);
    if (parent.Get() < 0) {
      return {errno, "Cannot open metadata parent"};
    }

    if ((ec = detail::SyncDirectory(locks.back().Get())) || (ec = detail::SyncDirectory(parent.Get()))) {
      return {ec.value(), "Cannot sync metadata directory"};
    }

    term_ = stored ? stored->term : 1;
    vote_ = *vote;
    locks_ = std::move(locks);
    return {};
  }

  butil::Status set_term_and_votedfor(int64_t term, const ::braft::PeerId& vote,
                                      const ::braft::VersionedGroupId&) override {
    auto status = Ready();
    if (!status.ok()) {
      return status;
    }

    if (term < 0) {
      return {EINVAL, "Negative term"};
    }

    auto text = vote.is_empty() ? std::nullopt : std::optional{vote.to_string()};
    if (auto ec = SaveHardState(path_, {.term = term, .voted_for = std::move(text)})) {
      failed_ = true;
      return {ec.value(), "Cannot save term and vote"};
    }

    term_ = term;
    vote_ = vote;
    return {};
  }

  butil::Status get_term_and_votedfor(int64_t* term, ::braft::PeerId* vote, const ::braft::VersionedGroupId&) override {
    auto status = Ready();
    if (!status.ok()) {
      return status;
    }

    *term = term_;
    *vote = vote_;
    return {};
  }

  ::braft::RaftMetaStorage* new_instance(const std::string& path) const override {
    const auto local = LocalPath(path, "");
    return local ? CreateFlatMetadata(*local) : nullptr;
  }

  butil::Status gc_instance(const std::string& path, const ::braft::VersionedGroupId&) const override {
    const auto local = LocalPath(path, "");
    return local ? DestroyFlatMetadata(*local) : butil::Status{EINVAL, "Invalid flat metadata path"};
  }

 private:
  butil::Status Ready() const {
    if (failed_) {
      return {EIO, "Metadata write failed. Reopen the store"};
    }

    return locks_.empty() ? butil::Status{EINVAL, "Metadata store is not open"} : butil::Status{};
  }

  fs::path path_;
  std::vector<detail::File> locks_;
  int64_t term_ = 1;
  ::braft::PeerId vote_;
  bool failed_ = false;
};

}  // namespace

::braft::RaftMetaStorage* CreateFlatMetadata(const fs::path& path) { return new FlatMetadata(path); }

butil::Status DestroyFlatMetadata(const fs::path& path) {
  std::error_code ec;
  const auto status = fs::symlink_status(path, ec);
  const bool missing = status.type() == fs::file_type::not_found;
  if (!missing && ec) {
    return {ec.value(), "Cannot find flat metadata directory"};
  }

  std::vector<detail::File> locks;
  if (!missing && ((ec = detail::LockDirectory(path, locks)) || (ec = detail::CheckFlatMetadata(path)))) {
    return {ec.value(), "Cannot lock flat metadata directory"};
  }

  auto parent = OpenParent(path);
  if (parent.Get() < 0) {
    return missing && errno == ENOENT ? butil::Status{} : butil::Status{errno, "Cannot open metadata parent"};
  }

  if (!missing) {
    fs::remove_all(path, ec);
    if (ec) {
      return {ec.value(), "Cannot remove flat metadata directory"};
    }
  }

  // The directory may have been removed by a call that failed to sync it.
  ec = detail::SyncDirectory(parent.Get());
  return ec ? butil::Status{ec.value(), "Cannot sync metadata removal"} : butil::Status{};
}

}  // namespace quorumkit::braft::legacy
