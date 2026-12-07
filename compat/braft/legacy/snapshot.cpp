#include "snapshot.hpp"

#include <braft/local_file_meta.pb.h>
#include <braft/raft.pb.h>
#include <braft/storage.h>

#include <algorithm>
#include <future>
#include <span>

namespace quorumkit::braft::legacy {
namespace {

void ListFiles(std::span<const SnapshotFile> files, std::vector<std::string>* names) {
  names->clear();
  names->reserve(files.size());
  for (const auto& file : files) {
    names->push_back(file.name);
  }
}

int GetFileMeta(std::span<const SnapshotFile> files, const std::string& name, google::protobuf::Message* result) {
  const auto file = std::ranges::find(files, name, &SnapshotFile::name);
  if (file == files.end()) {
    return -1;
  }

  if (!result) {
    return 0;
  }

  auto* metadata = dynamic_cast<::braft::LocalFileMeta*>(result);
  if (!metadata) {
    return -1;
  }

  metadata->Clear();
  if (file->user_meta) {
    metadata->set_user_meta(*file->user_meta);
  }

  if (file->source) {
    metadata->set_source(*file->source == FileSource::kLocal ? ::braft::FILE_SOURCE_LOCAL
                                                             : ::braft::FILE_SOURCE_REFERENCE);
  }

  if (file->checksum) {
    metadata->set_checksum(*file->checksum);
  }

  return 0;
}

class Writer final : public ::braft::SnapshotWriter {
 public:
  Writer(const std::filesystem::path& directory, std::vector<SnapshotFile>& files)
      : directory_(directory.string()), files_(files) {}

  std::string get_path() override { return directory_; }
  void list_files(std::vector<std::string>* names) override { ListFiles(files_, names); }
  int get_file_meta(const std::string& name, google::protobuf::Message* result) override {
    return GetFileMeta(files_, name, result);
  }

  int save_meta(const ::braft::SnapshotMeta&) override { return -1; }

  int add_file(const std::string& name, const google::protobuf::Message* metadata) override {
    if (GetFileMeta(files_, name, nullptr) == 0) {
      return -1;
    }

    SnapshotFile file{.name = name, .user_meta = {}, .source = {}, .checksum = {}};
    if (metadata) {
      const auto* local = dynamic_cast<const ::braft::LocalFileMeta*>(metadata);
      if (!local || (local->has_source() && local->source() != ::braft::FILE_SOURCE_LOCAL)) {
        return -1;
      }

      if (local->has_user_meta()) {
        file.user_meta = local->user_meta();
      }

      if (local->has_source()) {
        file.source = FileSource::kLocal;
      }

      if (local->has_checksum()) {
        file.checksum = local->checksum();
      }
    }

    files_.push_back(std::move(file));
    return 0;
  }

  int remove_file(const std::string& name) override {
    return std::erase_if(files_, [&](const auto& file) { return file.name == name; }) == 1 ? 0 : -1;
  }

 private:
  std::string directory_;
  std::vector<SnapshotFile>& files_;
};

class Reader final : public ::braft::SnapshotReader {
 public:
  Reader(const std::filesystem::path& directory, const SnapshotManifest& manifest)
      : directory_(directory.string()), manifest_(manifest) {}

  std::string get_path() override { return directory_; }
  void list_files(std::vector<std::string>* names) override { ListFiles(manifest_.files, names); }
  int get_file_meta(const std::string& name, google::protobuf::Message* result) override {
    return GetFileMeta(manifest_.files, name, result);
  }

  int load_meta(::braft::SnapshotMeta* result) override {
    result->Clear();
    result->set_last_included_index(manifest_.index);
    result->set_last_included_term(manifest_.term);
    for (const auto& peer : manifest_.peers) {
      result->add_peers(peer);
    }

    for (const auto& peer : manifest_.old_peers) {
      result->add_old_peers(peer);
    }

    return 0;
  }

  std::string generate_uri_for_copy() override { return {}; }

 private:
  std::string directory_;
  const SnapshotManifest& manifest_;
};

class Completion final : public ::braft::Closure {
 public:
  void Run() override {
    const auto code = status().error_code();
    auto done = std::move(done_);
    done.set_value(code);
  }

  std::future<int> GetFuture() { return done_.get_future(); }

 private:
  std::promise<int> done_;
};

std::error_code SnapshotError(int code) {
  if (code < 0) {
    return std::make_error_code(std::errc::io_error);
  }

  return {code, std::generic_category()};
}

}  // namespace

std::error_code SaveSnapshot(::braft::StateMachine& machine, const std::filesystem::path& directory,
                             std::vector<SnapshotFile>& files) {
  Writer writer(directory, files);
  Completion done;
  auto result = done.GetFuture();
  machine.on_snapshot_save(&writer, &done);
  const auto code = result.get();
  return SnapshotError(code ? code : writer.error_code());
}

std::error_code LoadSnapshot(::braft::StateMachine& machine, const std::filesystem::path& directory,
                             const SnapshotManifest& manifest) {
  Reader reader(directory, manifest);
  return SnapshotError(machine.on_snapshot_load(&reader));
}

}  // namespace quorumkit::braft::legacy
