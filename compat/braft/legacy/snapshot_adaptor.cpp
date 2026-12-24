#include "snapshot_adaptor.hpp"

#include <braft/local_file_meta.pb.h>
#include <fcntl.h>

#include <algorithm>
#include <array>
#include <cerrno>
#include <map>
#include <utility>

#include "../storage/file.hpp"
#include "quorumkit/braft/snapshot_download.hpp"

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

}  // namespace

std::error_code CopySnapshotPayload(const StagedSnapshot& stage, ::braft::SnapshotWriter& writer,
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

#ifdef QUORUMKIT_BRAFT_FILE_READER
std::error_code ExportSnapshotPayload(std::shared_ptr<::braft::SnapshotReader> reader,
                                      ::braft::FileSystemAdaptor* adaptor, SnapshotManifest manifest,
                                      const ExportImage& publish, SnapshotExport& offer) {
  std::vector<std::string> names;
  reader->list_files(&names);
  manifest.files.clear();
  manifest.files.reserve(names.size());

  FileMetadata metadata;
  for (const auto& name : names) {
    auto [file, inserted] = metadata.try_emplace(name);
    if (!inserted) {
      return std::make_error_code(std::errc::illegal_byte_sequence);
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

  auto image = std::make_shared<AdaptorImage>(std::move(reader), adaptor, std::move(metadata));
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

}  // namespace quorumkit::braft::legacy
