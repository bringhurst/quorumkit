#include <braft/raft.pb.h>
#include <braft/snapshot_throttle.h>

#include <algorithm>
#include <cerrno>
#include <limits>
#include <utility>

#include "snapshot.hpp"
#include "snapshot_adaptor.hpp"

#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
#include <braft/file_system_adaptor.h>
#endif

namespace quorumkit::braft::legacy {
namespace {

std::error_code Status(int code) {
  return code < 0 ? std::make_error_code(std::errc::io_error) : std::error_code(code, std::generic_category());
}

std::error_code Invalid() { return std::make_error_code(std::errc::illegal_byte_sequence); }

std::error_code ReadMetadata(::braft::SnapshotReader& reader, raft::SnapshotMetadata& result) {
  ::braft::SnapshotMeta meta;
  if (auto ec = Status(reader.load_meta(&meta))) {
    return ec;
  }

  if (!meta.IsInitialized() || meta.last_included_index() <= 0 || meta.last_included_term() <= 0) {
    return Invalid();
  }

  result = {.position = {.term = static_cast<uint64_t>(meta.last_included_term()),
                         .index = static_cast<uint64_t>(meta.last_included_index())},
            .voters = {.peers = {meta.peers().begin(), meta.peers().end()},
                       .old_peers = {meta.old_peers().begin(), meta.old_peers().end()}}};
  return {};
}

std::error_code MatchMetadata(::braft::SnapshotReader& reader, const raft::SnapshotMetadata& expected) {
  raft::SnapshotMetadata actual;
  if (auto ec = ReadMetadata(reader, actual)) {
    return ec;
  }

  if (actual.position.index != expected.position.index || actual.position.term != expected.position.term ||
      !std::ranges::is_permutation(actual.voters.peers, expected.voters.peers) ||
      !std::ranges::is_permutation(actual.voters.old_peers, expected.voters.old_peers)) {
    return Invalid();
  }

  return {};
}

SnapshotManifest Manifest(const raft::SnapshotMetadata& metadata) {
  return {.index = static_cast<int64_t>(metadata.position.index),
          .term = static_cast<int64_t>(metadata.position.term),
          .peers = metadata.voters.peers,
          .old_peers = metadata.voters.old_peers,
          .files = {}};
}

class RegisteredSnapshots final : public SnapshotBackend {
 public:
  RegisteredSnapshots(SnapshotExtension extension, SaveImage save, LoadImage load, SnapshotBackendOptions options)
      : extension_(std::move(extension)), save_(std::move(save)), load_(std::move(load)), throttle_(options.throttle) {
#ifdef QUORUMKIT_BRAFT_FILE_READER
    export_ = std::move(options.export_image);
#endif
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
    fs_ = options.file_system;
#endif
  }

  std::error_code Find(std::optional<raft::SnapshotMetadata>& latest) override {
    storage_.reset(extension_.type->new_instance(extension_.parameter));
    if (!storage_) {
      return std::make_error_code(std::errc::io_error);
    }
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
    if (fs_) {
      if (auto ec = Status(storage_->set_file_system_adaptor(fs_.get()))) {
        return ec;
      }
    }
#endif
    if (throttle_) {
      if (auto ec = Status(storage_->set_snapshot_throttle(throttle_.get()))) {
        return ec;
      }
    }

    if (auto ec = Status(storage_->init())) {
      return ec;
    }

    std::error_code ec;
    auto reader = Open(ec);
    if (ec == Status(ENODATA)) {
      latest.reset();
      return {};
    }
    if (ec) {
      return ec;
    }

    raft::SnapshotMetadata found;
    if ((ec = ReadMetadata(*reader, found))) {
      return ec;
    }

    latest = std::move(found);
    return {};
  }

  std::error_code Load(const raft::SnapshotMetadata& expected) override {
    std::error_code ec;
    auto reader = Open(ec);
    if (ec || (ec = MatchMetadata(*reader, expected))) {
      return ec;
    }

    return load_(*reader, expected);
  }

  raft::SnapshotPublication Capture(const raft::SnapshotMetadata& expected) override {
    if (expected.position.index > std::numeric_limits<int64_t>::max() ||
        expected.position.term > std::numeric_limits<int64_t>::max()) {
      return {.error = std::make_error_code(std::errc::value_too_large)};
    }

    const auto manifest = Manifest(expected);
    return Write([&](auto& writer) { return save_(writer, manifest); });
  }

  std::error_code Publish(const StagedSnapshot& stage) override {
    ::braft::FileSystemAdaptor* fs = nullptr;
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
    fs = fs_.get();
#endif
    return Write([&](auto& writer) { return CopySnapshotPayload(stage, writer, fs); }).error;
  }

  std::error_code Export(const raft::SnapshotMetadata& expected, SnapshotExport& offer) override {
    std::error_code ec;
    auto reader = Open(ec);
    if (ec || (ec = MatchMetadata(*reader, expected))) {
      return ec;
    }

    auto uri = reader->generate_uri_for_copy();
    if (uri.empty()) {
#ifdef QUORUMKIT_BRAFT_FILE_READER
      if (fs_ && export_) {
        return ExportSnapshotPayload(std::move(reader), fs_.get(), Manifest(expected), export_, offer);
      }
#endif
      return Status(EIO);
    }

    offer = {.uri = std::move(uri), .reader = std::move(reader)};
    return {};
  }

 private:
  std::shared_ptr<::braft::SnapshotReader> Open(std::error_code& ec) {
    errno = 0;
    auto* reader = storage_->open();
    if (!reader) {
      ec = Status(errno != 0 ? errno : EIO);
      return {};
    }

    ec.clear();
    return {reader, [storage = storage_](auto* open) { storage->close(open); }};
  }

  template <typename Prepare>
  raft::SnapshotPublication Write(Prepare prepare) {
    errno = 0;
    auto* writer = storage_->create();
    if (!writer) {
      return {.error = Status(errno != 0 ? errno : EIO)};
    }

    auto ec = prepare(*writer);
    if (ec) {
      writer->set_error(ec.value(), "%s", ec.message().c_str());
    }

    const auto closed = Status(storage_->close(writer));
    if (ec) {
      return {.error = ec};
    }

    // Close can fail after moving the new image into place.
    return {.error = closed, .published = true};
  }

  SnapshotExtension extension_;
  SaveImage save_;
  LoadImage load_;
  scoped_refptr<::braft::SnapshotThrottle> throttle_;
#ifdef QUORUMKIT_BRAFT_FILE_READER
  ExportImage export_;
#endif
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
  scoped_refptr<::braft::FileSystemAdaptor> fs_;
#endif
  std::shared_ptr<::braft::SnapshotStorage> storage_;
};

}  // namespace

std::shared_ptr<SnapshotBackend> MakeSnapshotBackend(SnapshotExtension extension, SaveImage save, LoadImage load,
                                                     SnapshotBackendOptions options) {
  return std::make_shared<RegisteredSnapshots>(std::move(extension), std::move(save), std::move(load),
                                               std::move(options));
}

}  // namespace quorumkit::braft::legacy
