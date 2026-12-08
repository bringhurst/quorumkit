#include <braft/local_file_meta.pb.h>
#include <braft/raft.pb.h>
#include <braft/snapshot_throttle.h>
#include <fcntl.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <limits>
#include <map>
#include <utility>

#include "../file.hpp"
#include "quorumkit/braft/snapshot_download.hpp"
#include "snapshot.hpp"

#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
#include <braft/file_system_adaptor.h>
#endif
#ifdef QUORUMKIT_BRAFT_FILE_READER
#include <braft/file_reader.h>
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

SnapshotManifest Manifest(const SnapshotMetadata& metadata) {
  return {.index = static_cast<int64_t>(metadata.position.index),
          .term = static_cast<int64_t>(metadata.position.term),
          .peers = metadata.voters.peers,
          .old_peers = metadata.voters.old_peers,
          .files = {}};
}

#ifdef QUORUMKIT_BRAFT_FILE_READER
class AdaptorFiles final : public ::braft::LocalDirReader {
 public:
  using LocalDirReader::LocalDirReader;

  std::error_code Read(const std::string& name, ::braft::LocalFileMeta& meta, uint64_t offset, std::span<char> out,
                       std::size_t& size, bool& eof) {
    if (!std::in_range<off_t>(offset)) {
      return Status(EINVAL);
    }

    butil::IOBuf bytes;
    if (auto ec =
            Status(read_file_with_meta(&bytes, name, &meta, static_cast<off_t>(offset), out.size(), &size, &eof))) {
      return ec;
    }

    const auto copied = bytes.copy_to(out.data(), bytes.size());
    std::ranges::fill(out.subspan(copied, size - copied), '\0');
    return {};
  }
};

using FileMetadata = std::map<std::string, ::braft::LocalFileMeta, std::less<>>;

struct AdaptorImage {
  AdaptorImage(std::shared_ptr<::braft::SnapshotReader> reader, ::braft::FileSystemAdaptor* fs, FileMetadata meta)
      : snapshot(std::move(reader)), metadata(std::move(meta)), files(fs, snapshot->get_path()) {}

  // The adaptor can use the metadata until its file closes.
  std::shared_ptr<::braft::SnapshotReader> snapshot;
  FileMetadata metadata;
  AdaptorFiles files;
};

std::error_code ExportAdaptorImage(std::shared_ptr<::braft::SnapshotReader> reader, ::braft::FileSystemAdaptor* fs,
                                   const SnapshotMetadata& expected, const ExportImage& publish,
                                   SnapshotExport& offer) {
  auto manifest = Manifest(expected);
  std::vector<std::string> names;
  reader->list_files(&names);
  FileMetadata metadata;
  for (const auto& name : names) {
    auto [file, inserted] = metadata.try_emplace(name);
    if (!inserted) {
      return Invalid();
    }

    if (auto ec = Status(reader->get_file_meta(name, &file->second))) {
      return ec;
    }

    const auto& meta = file->second;
    SnapshotFile row{.name = name, .user_meta = {}, .source = {}, .checksum = {}};
    if (meta.has_user_meta()) {
      row.user_meta = meta.user_meta();
    }
    if (meta.has_checksum()) {
      row.checksum = meta.checksum();
    }

    manifest.files.push_back(std::move(row));
  }

  auto image = std::make_shared<AdaptorImage>(std::move(reader), fs, std::move(metadata));
  if (!image->files.open()) {
    return Status(EIO);
  }

  return publish(
      manifest,
      [image = std::move(image)](std::string_view name, SnapshotFiles::Payload& file) {
        const auto it = image->metadata.find(name);
        if (it == image->metadata.cend()) {
          return Status(ENOENT);
        }

        file.read_some = [image, name = it->first, meta = &it->second](auto offset, auto out, auto& size, auto& eof) {
          return image->files.Read(name, *meta, offset, out, size, eof);
        };
        return std::error_code{};
      },
      offer);
}
#endif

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
  RegisteredSnapshots(SnapshotExtension extension, SaveImage save, LoadImage load, SnapshotBackendOptions options)
      : extension_(std::move(extension)), save_(std::move(save)), load_(std::move(load)), throttle_(options.throttle) {
#ifdef QUORUMKIT_BRAFT_FILE_READER
    export_ = std::move(options.export_image);
#endif
#ifdef QUORUMKIT_BRAFT_FILE_SYSTEM
    fs_ = options.file_system;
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

    const auto manifest = Manifest(expected);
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
#ifdef QUORUMKIT_BRAFT_FILE_READER
      if (fs_ && export_) {
        return ExportAdaptorImage(std::move(reader), fs_.get(), expected, export_, offer);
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
