#include "meta_storage.hpp"

#include <utility>

#include "peer_id.hpp"

namespace quorumkit::braft::legacy {
namespace {

std::error_code ErrorCode(const butil::Status& status) { return {status.error_code(), std::generic_category()}; }

class LegacyMeta final : public HardStateStorage {
 public:
  LegacyMeta(std::unique_ptr<::braft::RaftMetaStorage> store, ::braft::VersionedGroupId key)
      : store_(std::move(store)), key_(std::move(key)) {}

  std::error_code Load(HardState& state) const override {
    int64_t term = -1;
    ::braft::PeerId vote;
    if (auto ec = ErrorCode(store_->get_term_and_votedfor(&term, &vote, key_))) {
      return ec;
    }

    if (term < 0) {
      return std::make_error_code(std::errc::illegal_byte_sequence);
    }

    state = {.term = term, .voted_for = vote.is_empty() ? std::nullopt : std::optional{vote.to_string()}};
    return {};
  }

  std::error_code Save(const HardState& state) override {
    ::braft::PeerId vote;
    if (state.voted_for) {
      const auto peer = DecodePeerId(*state.voted_for);
      if (!peer || peer->is_empty() || peer->to_string() != *state.voted_for) {
        return std::make_error_code(std::errc::invalid_argument);
      }

      vote = *peer;
    }

    return ErrorCode(store_->set_term_and_votedfor(state.term, vote, key_));
  }

 private:
  std::unique_ptr<::braft::RaftMetaStorage> store_;
  ::braft::VersionedGroupId key_;
};

}  // namespace

std::optional<MetaStorageExtension> FindMetaStorageExtension(std::string_view uri) {
  return FindStorageExtension(uri, ::braft::meta_storage_extension(), {"local", "local-merged", "local-mixed"});
}

std::unique_ptr<HardStateStorage> OpenLegacyMeta(const MetaStorageExtension& extension,
                                                 const ::braft::VersionedGroupId& key, std::error_code& ec) {
  std::unique_ptr<::braft::RaftMetaStorage> store(extension.type->new_instance(extension.parameter));
  if (!store) {
    ec = std::make_error_code(std::errc::no_such_file_or_directory);
    return {};
  }

  if ((ec = ErrorCode(store->init()))) {
    return {};
  }

  return std::make_unique<LegacyMeta>(std::move(store), key);
}

}  // namespace quorumkit::braft::legacy
