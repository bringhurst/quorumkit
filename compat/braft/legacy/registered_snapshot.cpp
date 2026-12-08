#include <braft/local_file_meta.pb.h>
#include <braft/raft.pb.h>
#include <fcntl.h>

#include <algorithm>
#include <cerrno>
#include <limits>
#include <utility>

#include "../file.hpp"
#include "quorumkit/braft/snapshot_download.hpp"
#include "snapshot.hpp"

namespace quorumkit::braft::legacy {
namespace {

namespace fs = std::filesystem;

std::error_code Status(int code) {
  return code < 0 ? std::make_error_code(std::errc::io_error) : std::error_code(code, std::generic_category());
}

std::error_code Invalid() { return std::make_error_code(std::errc::illegal_byte_sequence); }

std::error_code ReadMetadata(::braft::SnapshotReader& reader, SnapshotMetadata& result) {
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

std::error_code MatchMetadata(::braft::SnapshotReader& reader, const SnapshotMetadata& expected) {
  SnapshotMetadata actual;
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

std::error_code CopyPayload(const StagedSnapshot& stage, ::braft::SnapshotWriter& writer) {
  const fs::path directory = writer.get_path();
  if (directory.empty()) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  const auto& manifest = stage.Manifest();
  for (const auto& file : manifest.files) {
    const auto target = directory / file.name;
    std::error_code ec;
    fs::create_directories(target.parent_path(), ec);
    if (ec) {
      return ec;
    }
    if (!fs::copy_file(stage.Directory() / file.name, target, ec)) {
      return ec ? ec : std::make_error_code(std::errc::file_exists);
    }

    const detail::File payload(open(target.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
    if (payload.Get() < 0) {
      return detail::SysError();
    }
    if ((ec = detail::SyncFile(payload.Get()))) {
      return ec;
    }

    ::braft::LocalFileMeta meta;
    if (file.user_meta) {
      meta.set_user_meta(*file.user_meta);
    }
    if (file.checksum) {
      meta.set_checksum(*file.checksum);
    }

    meta.set_source(::braft::FILE_SOURCE_LOCAL);
    if ((ec = Status(writer.add_file(file.name, &meta)))) {
      return ec;
    }
  }

  return SaveSnapshotMetadata(writer, manifest);
}

class RegisteredSnapshots final : public SnapshotBackend {
 public:
  RegisteredSnapshots(SnapshotExtension extension, SaveImage save, LoadImage load)
      : extension_(std::move(extension)), save_(std::move(save)), load_(std::move(load)) {}

  std::error_code Find(std::optional<SnapshotMetadata>& latest) override {
    storage_.reset(extension_.type->new_instance(extension_.parameter));
    if (!storage_) {
      return std::make_error_code(std::errc::io_error);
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

    SnapshotMetadata found;
    if ((ec = ReadMetadata(*reader, found))) {
      return ec;
    }

    latest = std::move(found);
    return {};
  }

  std::error_code Load(const SnapshotMetadata& expected) override {
    std::error_code ec;
    auto reader = Open(ec);
    if (ec || (ec = MatchMetadata(*reader, expected))) {
      return ec;
    }

    return load_(*reader);
  }

  SnapshotPublication Capture(const SnapshotMetadata& expected) override {
    if (expected.position.index > std::numeric_limits<int64_t>::max() ||
        expected.position.term > std::numeric_limits<int64_t>::max()) {
      return {.error = std::make_error_code(std::errc::value_too_large)};
    }

    const SnapshotManifest manifest{.index = static_cast<int64_t>(expected.position.index),
                                    .term = static_cast<int64_t>(expected.position.term),
                                    .peers = expected.voters.peers,
                                    .old_peers = expected.voters.old_peers,
                                    .files = {}};
    return Write([&](auto& writer) { return save_(writer, manifest); });
  }

  std::error_code Publish(const StagedSnapshot& stage) override {
    return Write([&](auto& writer) { return CopyPayload(stage, writer); }).error;
  }

  std::error_code Export(const SnapshotMetadata& expected, SnapshotExport& offer) override {
    std::error_code ec;
    auto reader = Open(ec);
    if (ec || (ec = MatchMetadata(*reader, expected))) {
      return ec;
    }

    auto uri = reader->generate_uri_for_copy();
    if (uri.empty()) {
      return std::make_error_code(std::errc::io_error);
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
  SnapshotPublication Write(Prepare prepare) {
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
  std::shared_ptr<::braft::SnapshotStorage> storage_;
};

}  // namespace

std::shared_ptr<SnapshotBackend> MakeSnapshotBackend(SnapshotExtension extension, SaveImage save, LoadImage load) {
  return std::make_shared<RegisteredSnapshots>(std::move(extension), std::move(save), std::move(load));
}

}  // namespace quorumkit::braft::legacy
