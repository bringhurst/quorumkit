#include <braft/file_system_adaptor.h>

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <string>
#include <string_view>

#ifdef QUORUMKIT_BRAFT_PROTOBUF_FILE
#include <braft/protobuf_file.h>
#include <google/protobuf/wrappers.pb.h>
#endif

#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
#include <braft/local_storage.pb.h>
#include <braft/snapshot.h>
#endif

namespace {

class BufferedReader final : public braft::BufferedSequentialReadFileAdaptor {
 public:
  unsigned calls = 0;

 private:
  int do_read(butil::IOPortal* portal, size_t needed, size_t* read) override {
    ++calls;
    if (calls == 1) {
      assert(needed == 2);
      assert(portal->append("a") == 0);
      *read = 4;
    } else {
      assert(calls == 2 && needed == 4);
      assert(portal->append("b") == 0);
      *read = 1;
    }

    return 0;
  }
};

void ReadSparseWindow() {
  BufferedReader file;
  butil::IOPortal data;
  assert(file.read(&data, 0, 2) == 2 && data.to_string() == "a" && file.calls == 1);
  data.clear();
  assert(file.read(&data, 1, 7) == 4 && file.calls == 2);
  assert(data.to_string() == std::string("\0\0\0b", 4) && file.size() == 5);
  data.clear();
  assert(file.read(&data, 0, 1) == -1 && errno == EINVAL);
  assert(file.read(&data, 5, 1) == 0 && file.calls == 2);
}

class BufferedWriter final : public braft::BufferedSequentialWriteFileAdaptor {
 public:
  bool fail = false;
  std::string bytes;

 private:
  int do_write(const butil::IOBuf& data, size_t* written) override {
    if (fail) {
      errno = ENOSPC;
      return -1;
    }

    *written = data.append_to(&bytes, std::min<size_t>(data.size(), 2));
    return 0;
  }

  void seek(off_t offset) override {
    bytes.resize(static_cast<size_t>(offset));
    BufferedSequentialWriteFileAdaptor::seek(offset);
  }
};

void FinishPartialWrite() {
  BufferedWriter file;
  butil::IOBuf data;
  assert(data.append("abc") == 0);
  assert(file.write(data, 0) == 3 && file.bytes == "ab" && !file.close());
  assert(file.write(data, 5) == -1 && errno == EINVAL);
  assert(file.write({}, 3) == 0 && file.bytes == "abc" && file.close());
  assert(file.write(data, 5) == 3 && file.bytes == std::string("abc\0\0ab", 7));
  file.fail = true;
  assert(file.write({}, 8) == -1 && errno == ENOSPC);
  file.fail = false;
  assert(file.write({}, 8) == -1 && errno == ENOSPC && !file.close());
}

#ifdef QUORUMKIT_BRAFT_PROTOBUF_FILE
class TrackingFileSystem final : public braft::PosixFileSystemAdaptor {
 public:
  bool rename(const std::string& from, const std::string& to) override {
    if (fail_publish) {
      return false;
    }

    return PosixFileSystemAdaptor::rename(from, to);
  }

  bool fail_publish = false;
};

void RoundTripProtobufFile(const std::string& directory) {
  const auto path = directory + "/record";
  braft::ProtoBufFile local(path.c_str());
  google::protobuf::StringValue value;
  assert(local.load(&value) == -1);
  value.set_value("x");
  assert(local.save(&value, true) == 0);
  {
    std::ifstream stored(path, std::ios::binary);
    const std::string bytes{std::istreambuf_iterator<char>(stored), {}};
    assert(bytes == std::string("\0\0\0\3\n\1x", 7));
  }

  auto* fs = new TrackingFileSystem;
  braft::ProtoBufFile custom(path, fs);
  value.Clear();
  assert(custom.load(&value) == 0 && value.value() == "x");
  fs->fail_publish = true;
  value.set_value("y");
  assert(custom.save(&value, false) == -1);
  assert(local.load(&value) == 0 && value.value() == "x");

  fs->fail_publish = false;
  value.Clear();
  assert(custom.save(&value, false) == 0);
  value.set_value("x");
  assert(local.load(&value) == 0 && value.value().empty());

  for (const auto bytes :
       {std::string_view("\0\0\0\3\n", 5), std::string_view("\0\0\0\1\x80", 5), std::string_view("\x80\0\0\0", 4)}) {
    std::ofstream damaged(path, std::ios::binary);
    damaged.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    damaged.close();
    assert(local.load(&value) == -1);
  }

  assert(fs->delete_file(path, false));
}
#endif

#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
void RoundTripSnapshotMetaTable(const std::string& directory) {
  const auto path = directory + "/__raft_snapshot_meta";
  braft::SnapshotMeta position;
  position.set_last_included_index(42);
  position.set_last_included_term(3);
  position.add_peers("127.0.0.1:8100:0");
  position.add_old_peers("127.0.0.1:8200:0");

  braft::LocalFileMeta file;
  file.set_source(braft::FILE_SOURCE_REFERENCE);
  file.set_checksum("app-checksum");
  file.set_user_meta("opaque");

  braft::LocalSnapshotMetaTable table;
  assert(!table.has_meta());
  table.set_meta(position);
  assert(table.add_file("nested/state", file) == 0);
  assert(table.add_file("nested/state", {}) == -1);
  assert(table.add_file("header", {}) == 0);
  assert(table.save_to_file(braft::default_file_system(), path) == 0);

  braft::LocalSnapshotPbMeta disk;
  assert(braft::ProtoBufFile(path).load(&disk) == 0);
  assert(disk.meta().SerializeAsString() == position.SerializeAsString());
  assert(disk.files_size() == 2 && disk.files(1).name() == "nested/state");
  assert(disk.files(1).meta().SerializeAsString() == file.SerializeAsString());

  butil::IOBuf remote;
  assert(table.save_to_iobuf_as_remote(&remote) == 0);
  braft::LocalSnapshotPbMeta offer;
  assert(offer.ParseFromString(remote.to_string()));
  assert(offer.meta().SerializeAsString() == position.SerializeAsString());
  assert(offer.files_size() == 2 && offer.files(1).name() == "nested/state");
  assert(!offer.files(1).meta().has_source());
  assert(offer.files(1).meta().checksum() == "app-checksum" && offer.files(1).meta().user_meta() == "opaque");

  braft::LocalSnapshotMetaTable restored;
  assert(restored.load_from_file(braft::default_file_system(), path) == 0);
  assert(restored.get_file_meta("nested/state", &file) == 0 && file.source() == braft::FILE_SOURCE_REFERENCE);
  assert(restored.load_from_iobuf_as_remote(remote) == 0);
  assert(restored.get_file_meta("nested/state", &file) == 0 && !file.has_source());
  assert(restored.remove_file("header") == 0 && restored.remove_file("header") == -1);

  butil::IOBuf damaged;
  assert(damaged.append("\x80", 1) == 0);
  assert(restored.load_from_iobuf_as_remote(damaged) == -1);
  std::vector<std::string> names;
  restored.list_files(&names);
  assert(names == std::vector<std::string>{"nested/state"});
  assert(restored.has_meta() && restored.meta().last_included_index() == 42);
  assert(restored.load_from_iobuf_as_remote({}) == 0 && !restored.has_meta());
  restored.list_files(&names);
  assert(names.empty());
}
#endif

}  // namespace

int main() {
  ReadSparseWindow();
  FinishPartialWrite();

  auto pattern = (std::filesystem::temp_directory_path() / "quorumkit-braft-fs.XXXXXX").string();
  assert(mkdtemp(pattern.data()) != nullptr);

  auto* fs = braft::default_file_system();
  assert(fs && fs == braft::default_file_system());
  butil::File::Error error;
  assert(!braft::create_sub_directory(pattern, "new/../other", fs, &error));
  assert(!fs->path_exists(pattern + "/new") && error == butil::File::FILE_ERROR_INVALID_URL);
  assert(!braft::create_sub_directory(pattern, "/root", fs, &error));
  assert(braft::create_sub_directory(pattern, "nested/snapshot", fs, &error));

  const auto directory = pattern + "/nested/snapshot";
  const auto path = directory + "/state";
  assert(fs->directory_exists(directory) && !fs->path_exists(path));
  assert(!fs->open(path, O_RDONLY, nullptr, &error) && braft::file_error_to_os_error(error) == ENOENT);
  std::unique_ptr<braft::FileAdaptor> file(fs->open(path, O_RDWR | O_CREAT | O_EXCL | O_CLOEXEC, nullptr, &error));
  assert(file && error == butil::File::FILE_OK);

  butil::IOBuf data;
  assert(data.append("checkpoint") == 0);
  assert(file->write(data, 3) == 10 && file->size() == 13);
  assert(file->sync());

  butil::IOPortal read;
  assert(file->read(&read, 9, 20) == 4 && read.to_string() == "oint");
  assert(file->read(&read, 13, 1) == 0);
  assert(file->close() && file->close());
  file.reset();

  auto renamed = directory + "/renamed";
  assert(fs->rename(path, renamed) && fs->link(renamed, path));
  assert(fs->delete_file(renamed, false) && fs->path_exists(path));
  std::unique_ptr<braft::DirReader> reader(fs->directory_reader(directory));
  assert(reader && reader->is_valid() && reader->next());
  assert(std::string_view(reader->name()) == "state" && !reader->next());
  reader.reset();

#ifdef QUORUMKIT_BRAFT_PROTOBUF_FILE
  RoundTripProtobufFile(directory);
#endif
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  RoundTripSnapshotMetaTable(directory);
#endif

  assert(fs->delete_file(pattern, true) && !fs->path_exists(pattern));
}
