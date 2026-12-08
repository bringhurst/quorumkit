#include <braft/local_file_meta.pb.h>
#include <braft/raft.pb.h>
#include <fcntl.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <limits>
#include <utility>

#include "../file.hpp"
#include "quorumkit/braft/snapshot_download.hpp"
#include "snapshot.hpp"

#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
#include <braft/file_system_adaptor.h>
#endif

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

#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
std::error_code FileError(butil::File::Error error) {
  return Status(error == butil::File::FILE_OK ? EIO : ::braft::file_error_to_os_error(error));
}

std::error_code CopyToAdaptor(const fs::path& source, const fs::path& target, const ::braft::LocalFileMeta& meta,
                              ::braft::FileSystemAdaptor& fs) {
  const detail::File input(open(source.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
  if (input.Get() < 0) {
    return detail::SysError();
  }

  auto error = butil::File::FILE_OK;
  if (!fs.create_directory(target.parent_path().string(), &error, true)) {
    return FileError(error);
  }

  const std::unique_ptr<::braft::FileAdaptor> output(
      fs.open(target.string(), O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, &meta, &error));
  if (!output) {
    return FileError(error);
  }

  std::error_code ec;
  off_t offset = 0;
  std::array<char, 32 * 1024> chunk;
  for (;;) {
    const auto count = read(input.Get(), chunk.data(), chunk.size());
    if (count < 0 && errno == EINTR) {
      continue;
    }
    if (count < 0) {
      ec = detail::SysError();
      break;
    }
    if (count == 0) {
      break;
    }

    butil::IOBuf bytes;
    if (bytes.append(chunk.data(), static_cast<std::size_t>(count)) != 0 || output->write(bytes, offset) != count) {
      ec = Status(EIO);
      break;
    }

    offset += count;
  }

  if (!ec && !output->sync()) {
    ec = Status(EIO);
  }
  if (!output->close() && !ec) {
    ec = Status(EIO);
  }

  return ec;
}
#endif

std::error_code CopyToPosix(const fs::path& source, const fs::path& target) {
  std::error_code ec;
  fs::create_directories(target.parent_path(), ec);
  if (ec) {
    return ec;
  }
  if (!fs::copy_file(source, target, ec)) {
    return ec ? ec : std::make_error_code(std::errc::file_exists);
  }

  const detail::File payload(open(target.c_str(), O_RDONLY | O_CLOEXEC | O_NOFOLLOW));
  return payload.Get() < 0 ? detail::SysError() : detail::SyncFile(payload.Get());
}

std::error_code CopyPayload(const StagedSnapshot& stage, ::braft::SnapshotWriter& writer,
                            ::braft::FileSystemAdaptor* adaptor) {
#ifndef QUORUMKIT_BRAFT_FILE_SYSTEM
  (void)adaptor;
#endif
  const fs::path directory = writer.get_path();
  if (directory.empty()) {
    return std::make_error_code(std::errc::invalid_argument);
  }

  const auto& manifest = stage.Manifest();
  for (const auto& file : manifest.files) {
    ::braft::LocalFileMeta meta;
    if (file.user_meta) {
      meta.set_user_meta(*file.user_meta);
    }
    if (file.checksum) {
      meta.set_checksum(*file.checksum);
    }

    meta.set_source(::braft::FILE_SOURCE_LOCAL);
    const auto source = stage.Directory() / file.name;
    const auto target = directory / file.name;
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
    auto ec = adaptor ? CopyToAdaptor(source, target, meta, *adaptor) : CopyToPosix(source, target);
#else
    auto ec = CopyToPosix(source, target);
#endif
    if (ec || (ec = Status(writer.add_file(file.name, &meta)))) {
      return ec;
    }
  }

  return SaveSnapshotMetadata(writer, manifest);
}

class RegisteredSnapshots final : public SnapshotBackend {
 public:
  RegisteredSnapshots(SnapshotExtension extension, SaveImage save, LoadImage load, ::braft::FileSystemAdaptor* fs)
      : extension_(std::move(extension)), save_(std::move(save)), load_(std::move(load)) {
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
    fs_ = fs;
#else
    (void)fs;
#endif
  }

  std::error_code Find(std::optional<SnapshotMetadata>& latest) override {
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
    ::braft::FileSystemAdaptor* fs = nullptr;
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
    fs = fs_.get();
#endif
    return Write([&](auto& writer) { return CopyPayload(stage, writer, fs); }).error;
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
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
  scoped_refptr<::braft::FileSystemAdaptor> fs_;
#endif
  std::shared_ptr<::braft::SnapshotStorage> storage_;
};

}  // namespace

std::shared_ptr<SnapshotBackend> MakeSnapshotBackend(SnapshotExtension extension, SaveImage save, LoadImage load,
                                                     ::braft::FileSystemAdaptor* fs) {
  return std::make_shared<RegisteredSnapshots>(std::move(extension), std::move(save), std::move(load), fs);
}

}  // namespace quorumkit::braft::legacy
