#include <braft/local_storage.pb.h>
#include <braft/protobuf_file.h>
#include <braft/snapshot.h>

#include <map>
#include <string>
#include <vector>

namespace braft {
namespace {

using FileTable = std::map<std::string, LocalFileMeta>;

LocalSnapshotPbMeta Encode(const SnapshotMeta& meta, const FileTable& files, bool remote) {
  LocalSnapshotPbMeta encoded;
  if (meta.IsInitialized()) {
    *encoded.mutable_meta() = meta;
  }

  for (const auto& [name, metadata] : files) {
    auto* file = encoded.add_files();
    file->set_name(name);
    *file->mutable_meta() = metadata;
    if (remote) {
      file->mutable_meta()->clear_source();
    }
  }

  return encoded;
}

void Decode(LocalSnapshotPbMeta& encoded, SnapshotMeta& meta, FileTable& files) {
  FileTable next;
  for (auto& file : *encoded.mutable_files()) {
    next[file.name()].Swap(file.mutable_meta());
  }

  meta.Swap(encoded.mutable_meta());
  files.swap(next);
}

}  // namespace

LocalSnapshotMetaTable::LocalSnapshotMetaTable() = default;
LocalSnapshotMetaTable::~LocalSnapshotMetaTable() = default;

int LocalSnapshotMetaTable::add_file(const std::string& filename, const LocalFileMeta& metadata) {
  return _file_map.try_emplace(filename, metadata).second ? 0 : -1;
}

int LocalSnapshotMetaTable::remove_file(const std::string& filename) { return _file_map.erase(filename) == 1 ? 0 : -1; }

int LocalSnapshotMetaTable::save_to_file(FileSystemAdaptor* fs, const std::string& path) const {
  const auto encoded = Encode(_meta, _file_map, false);
  return ProtoBufFile(path, fs).save(&encoded, true);
}

int LocalSnapshotMetaTable::load_from_file(FileSystemAdaptor* fs, const std::string& path) {
  LocalSnapshotPbMeta encoded;
  if (ProtoBufFile(path, fs).load(&encoded) != 0) {
    return -1;
  }

  Decode(encoded, _meta, _file_map);
  return 0;
}

int LocalSnapshotMetaTable::get_file_meta(const std::string& filename, LocalFileMeta* metadata) const {
  const auto file = _file_map.find(filename);
  if (file == _file_map.end()) {
    return -1;
  }

  if (metadata) {
    *metadata = file->second;
  }

  return 0;
}

void LocalSnapshotMetaTable::list_files(std::vector<std::string>* files) const {
  if (!files) {
    return;
  }

  files->clear();
  files->reserve(_file_map.size());
  for (const auto& [name, _] : _file_map) {
    files->push_back(name);
  }
}

int LocalSnapshotMetaTable::save_to_iobuf_as_remote(butil::IOBuf* buffer) const {
  if (!buffer) {
    return -1;
  }

  const auto encoded = Encode(_meta, _file_map, true);
  butil::IOBuf bytes;
  {
    butil::IOBufAsZeroCopyOutputStream stream(&bytes);
    if (!encoded.SerializeToZeroCopyStream(&stream)) {
      return -1;
    }
  }

  buffer->swap(bytes);
  return 0;
}

int LocalSnapshotMetaTable::load_from_iobuf_as_remote(const butil::IOBuf& buffer) {
  LocalSnapshotPbMeta encoded;
  butil::IOBufAsZeroCopyInputStream stream(buffer);
  if (!encoded.ParseFromZeroCopyStream(&stream)) {
    return -1;
  }

  Decode(encoded, _meta, _file_map);
  return 0;
}

std::string LocalSnapshot::get_path() { return {}; }

void LocalSnapshot::list_files(std::vector<std::string>* files) { _meta_table.list_files(files); }

int LocalSnapshot::get_file_meta(const std::string& filename, google::protobuf::Message* file_meta) {
  auto* metadata = dynamic_cast<LocalFileMeta*>(file_meta);
  if (file_meta && !metadata) {
    return -1;
  }

  return _meta_table.get_file_meta(filename, metadata);
}

}  // namespace braft
