#include "snapshot.hpp"

#include <braft/local_file_meta.pb.h>
#include <braft/raft.pb.h>

#include <algorithm>
#include <future>
#include <span>
#include <utility>

#include "../snapshot_names.hpp"
#include "local_snapshot.hpp"
#include "services.hpp"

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

std::error_code RunSnapshotSave(::braft::StateMachine& machine, ::braft::SnapshotWriter& writer) {
  Completion done;
  auto result = done.GetFuture();
  machine.on_snapshot_save(&writer, &done);
  const auto code = result.get();
  return SnapshotError(code ? code : writer.error_code());
}

}  // namespace

void Writer::list_files(std::vector<std::string>* names) { ListFiles(manifest_.files, names); }

int Writer::get_file_meta(const std::string& name, google::protobuf::Message* result) {
  return GetFileMeta(manifest_.files, name, result);
}

int Writer::save_meta(const ::braft::SnapshotMeta& meta) {
  if (!stage_ || !meta.IsInitialized()) {
    return -1;
  }

  manifest_.index = meta.last_included_index();
  manifest_.term = meta.last_included_term();
  manifest_.peers.assign(meta.peers().begin(), meta.peers().end());
  manifest_.old_peers.assign(meta.old_peers().begin(), meta.old_peers().end());
  return 0;
}

int Writer::add_file(const std::string& name, const google::protobuf::Message* metadata) {
  if (!detail::ValidSnapshotPayloadName(name) || GetFileMeta(manifest_.files, name, nullptr) == 0) {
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

  manifest_.files.push_back(std::move(file));
  return 0;
}

int Writer::remove_file(const std::string& name) {
  return std::erase_if(manifest_.files, [&](const auto& file) { return file.name == name; }) == 1 ? 0 : -1;
}

void Reader::list_files(std::vector<std::string>* names) { ListFiles(manifest_.files, names); }

int Reader::get_file_meta(const std::string& name, google::protobuf::Message* result) {
  return GetFileMeta(manifest_.files, name, result);
}

int Reader::load_meta(::braft::SnapshotMeta* result) {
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

std::string Reader::generate_uri_for_copy() {
  std::scoped_lock lock(export_mutex_);
  if (exported_.reader) {
    return exported_.uri;
  }

  auto runtime = address_.port > 0 ? FindRuntime(address_) : nullptr;
  if (!runtime) {
    return {};
  }

  const PublishedSnapshot snapshot{.directory = directory_, .manifest = manifest_};
  const auto address = butil::endpoint2str(address_);
  if (runtime->ExportSnapshot(snapshot, address.c_str(), exported_, rate_)) {
    return {};
  }

  return exported_.uri;
}

std::error_code SaveSnapshot(::braft::StateMachine& machine, const std::filesystem::path& directory,
                             std::vector<SnapshotFile>& files) {
  Writer writer(directory);
  if (auto error = RunSnapshotSave(machine, writer)) {
    return error;
  }

  files = writer.TakeFiles();
  return {};
}

std::error_code SaveSnapshot(::braft::StateMachine& machine, ::braft::SnapshotWriter& writer,
                             const SnapshotManifest& manifest) {
  if (auto error = RunSnapshotSave(machine, writer)) {
    return error;
  }

  return SaveSnapshotMetadata(writer, manifest);
}

std::error_code SaveSnapshotMetadata(::braft::SnapshotWriter& writer, const SnapshotManifest& manifest) {
  ::braft::SnapshotMeta meta;
  meta.set_last_included_index(manifest.index);
  meta.set_last_included_term(manifest.term);
  for (const auto& peer : manifest.peers) {
    meta.add_peers(peer);
  }

  for (const auto& peer : manifest.old_peers) {
    meta.add_old_peers(peer);
  }

  return SnapshotError(writer.save_meta(meta));
}

std::error_code LoadSnapshot(::braft::StateMachine& machine, const std::filesystem::path& directory,
                             const SnapshotManifest& manifest) {
  Reader reader(directory, manifest);
  return SnapshotError(machine.on_snapshot_load(&reader));
}

}  // namespace quorumkit::braft::legacy
