#include <braft/file_system_adaptor.h>

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <future>
#include <iterator>
#include <limits>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#ifdef QUORUMKIT_BRAFT_FILE_READER
#include <braft/file_reader.h>
#endif

#ifdef QUORUMKIT_BRAFT_FILE_SERVICE
#include <braft/file_service.h>
#include <braft/util.h>
#include <brpc/channel.h>
#include <brpc/controller.h>
#include <brpc/server.h>
#include <gflags/gflags.h>

#include "quorumkit/braft/file_pieces.hpp"
#endif

#ifdef QUORUMKIT_BRAFT_FILE_COPIER
#include <braft/remote_file_copier.h>
#endif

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

#ifdef QUORUMKIT_BRAFT_FILE_READER
class ReaderFileSystem final : public braft::PosixFileSystemAdaptor {
 public:
  bool open_snapshot(const std::string& path) override {
    assert(path == "image" && !opened);
    opened = true;
    return true;
  }

  void close_snapshot(const std::string& path) override {
    assert(path == "image" && opened && opens == closes);
    opened = false;
  }

  braft::FileAdaptor* open(const std::string& path, int flags, const google::protobuf::Message*,
                           butil::File::Error* error) override {
    assert(opened && (flags & O_ACCMODE) == O_RDONLY && opens == closes);
    if (path != "image/first" && path != "image/nested/second") {
      *error = butil::File::FILE_ERROR_NOT_FOUND;
      return nullptr;
    }

    ++opens;
    return new File(*this, path == "image/first" ? "abcdef" : "next");
  }

  std::function<void()> during_read;
  bool opened = false;
  bool fail_size = true;
  unsigned opens = 0;
  unsigned closes = 0;

 private:
  class File final : public braft::FileAdaptor {
   public:
    File(ReaderFileSystem& fs, std::string_view data) : fs_(fs), data_(data) {}

    ssize_t write(const butil::IOBuf&, off_t) override { return -1; }
    ssize_t read(butil::IOPortal* out, off_t offset, size_t count) override {
      if (fs_.during_read) {
        fs_.during_read();
      }

      if (static_cast<size_t>(offset) >= data_.size()) {
        return 0;
      }

      const auto bytes = data_.substr(static_cast<size_t>(offset), count);
      return out->append(bytes.data(), bytes.size()) == 0 ? static_cast<ssize_t>(bytes.size()) : -1;
    }

    ssize_t size() override { return std::exchange(fs_.fail_size, false) ? -1 : static_cast<ssize_t>(data_.size()); }
    bool sync() override { return false; }
    bool close() override {
      ++fs_.closes;
      return true;
    }

   private:
    ReaderFileSystem& fs_;
    std::string_view data_;
  };
};

void ReadSnapshotDirectory() {
  scoped_refptr<ReaderFileSystem> fs = new ReaderFileSystem;
  {
    braft::LocalDirReader reader(fs.get(), "image");
    assert(reader.open() && reader.path() == "image");

    butil::IOBuf data;
    size_t count = 0;
    bool eof = false;
    const auto read = [&](const std::string& name, off_t offset, size_t length) {
      return reader.read_file(&data, name, offset, length, true, &count, &eof);
    };
    assert(read("/first", 0, 4) == EINVAL && read("../first", 0, 4) == EINVAL);
    assert(read("first", std::numeric_limits<off_t>::max(), 2) == EINVAL);
    assert(read("first", 1, 4) == EINVAL && fs->opens == 0);

    fs->during_read = [&] { assert(read("first", 0, 3) == EAGAIN); };
    assert(read("first", 0, 3) == EIO && data.empty() && count == 0 && !eof);
    fs->during_read = {};
    assert(read("first", 0, 3) == 0 && data.to_string() == "abc" && count == 3 && !eof);
    assert(read("nested/second", 0, 4) == EINVAL);
    assert(read("first", 3, 3) == 0 && data.to_string() == "def" && count == 3 && eof);
    assert(read("missing", 0, 4) == ENOENT);
    assert(read("nested/second", 0, 9) == 0 && data.to_string() == "next" && count == 4 && eof);
    assert(fs->opens == 2 && fs->closes == 1);
  }

  assert(!fs->opened && fs->closes == 2);
}
#endif

#ifdef QUORUMKIT_BRAFT_FILE_SERVICE
class ExportedFile final : public braft::FileReader {
 public:
  ExportedFile(int64_t& id, std::atomic<unsigned>& closed) : id_(id), closed_(closed) {}
  ~ExportedFile() override { ++closed_; }

  int read_file(butil::IOBuf* data, const std::string& name, off_t offset, size_t count, bool read_partly, size_t* size,
                bool* eof) const override {
    assert(closed_ == 0 && name == "state" && offset == 5 && count == 5 && read_partly);
    if (remove_on_read) {
      assert(braft::file_service_remove(id_) == 0 && closed_ == 0);
      assert(data->append("data", 4) == 0);
    } else {
      assert(data->append("\0\0\0\0", 4) == 0);
    }

    *size = 4;
    *eof = true;
    return 0;
  }

  const std::string& path() const override { return path_; }

  std::atomic<bool> remove_on_read = false;

 private:
  const std::string path_ = "image";
  int64_t& id_;
  std::atomic<unsigned>& closed_;
};

void PackSparseSegments() {
  braft::FileSegData writer;
  butil::IOBuf bytes;
  assert(bytes.append("ab") == 0);
  writer.append(bytes, 3);
  char following[] = "cd";
  writer.append(following, 5, 2);
  writer.append(bytes, 12);

  const auto payload = writer.data().to_string();
  std::vector<quorumkit::braft::FilePiece> pieces;
  assert(!quorumkit::braft::DecodeFilePieces(payload, 0, 14, pieces));
  assert(pieces.size() == 2);
  assert(pieces[0].offset == 3 && pieces[0].data == "abcd");
  assert(pieces[1].offset == 12 && pieces[1].data == "ab");

  braft::FileSegData reader(writer.data());
  uint64_t offset = 0;
  assert(reader.next(&offset, &bytes) == 4 && offset == 3 && bytes.to_string() == "abcd");
  assert(reader.next(&offset, &bytes) == 2 && offset == 12 && bytes.to_string() == "ab");
  assert(reader.next(&offset, &bytes) == 0 && bytes.empty());

  butil::IOBuf truncated(writer.data());
  truncated.pop_back(1);
  braft::FileSegData short_reader(truncated);
  assert(short_reader.next(&offset, &bytes) == 4);
  errno = 0;
  assert(short_reader.next(&offset, &bytes) == 0 && bytes.empty() && errno == EILSEQ);
}

void ServeRegisteredFile() {
  int64_t id = 0;
  std::atomic<unsigned> closed = 0;
  auto* file = new ExportedFile(id, closed);
  assert(braft::file_service_add(file, &id) == 0);

  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_file_check_hole", "true").empty());
  brpc::Server server;
  assert(server.AddService(braft::file_service(), brpc::SERVER_DOESNT_OWN_SERVICE) == 0);
  brpc::ServerOptions options;
  options.has_builtin_services = false;
  assert(server.Start("127.0.0.1:0", &options) == 0);
  brpc::Channel channel;
  brpc::ChannelOptions channel_options;
  channel_options.protocol = brpc::PROTOCOL_BAIDU_STD;
  channel_options.max_retry = 0;
  assert(channel.Init(server.listen_address(), &channel_options) == 0);
  braft::FileService_Stub service(&channel);

  braft::GetFileRequest request;
  request.set_reader_id(id);
  request.set_filename("state");
  request.set_offset(5);
  request.set_count(0);
  request.set_read_partly(true);

  braft::GetFileResponse reply;
  brpc::Controller call;
  service.get_file(&call, &request, &reply, nullptr);
  assert(call.ErrorCode() == brpc::EREQUEST && !reply.has_eof());

  call.Reset();
  request.set_count(5);
  service.get_file(&call, &request, &reply, nullptr);
  assert(!call.Failed() && reply.eof() && reply.read_size() == 4 && call.response_attachment().empty());

  call.Reset();
  reply.Clear();
  file->remove_on_read = true;
  service.get_file(&call, &request, &reply, nullptr);
  assert(!call.Failed() && closed == 1 && reply.eof() && reply.read_size() == 4);
  const auto attachment = call.response_attachment().to_string();
  std::vector<quorumkit::braft::FilePiece> pieces;
  assert(!quorumkit::braft::DecodeFilePieces(attachment, 5, 4, pieces));
  assert(pieces.size() == 1 && pieces.front().offset == 5 && pieces.front().data == "data");

  call.Reset();
  reply.Clear();
  service.get_file(&call, &request, &reply, nullptr);
  assert(call.ErrorCode() == ENOENT && !reply.has_eof() && braft::file_service_remove(id) == -1);
  server.Stop(0);
  server.Join();
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_file_check_hole", "false").empty());
}
#endif

#if defined(QUORUMKIT_BRAFT_FILE_COPIER) && defined(QUORUMKIT_BRAFT_FILE_SERVICE)
class CopySource final : public braft::FileReader {
 public:
  explicit CopySource(std::shared_future<void> release) : release_(std::move(release)) {}

  int read_file(butil::IOBuf* data, const std::string& name, off_t offset, size_t count, bool partly, size_t* size,
                bool* eof) const override {
    assert(count == 4 && partly);
    if (name == "blocked") {
      entered.set_value();
      release_.wait();
      return EIO;
    }

    assert((name == "image" || name == "retry") && (offset == 0 || offset == 4));
    if (offset == 0) {
      if (name == "retry" && retries_++ == 0) {
        return EIO;
      }

      assert(data->append("a") == 0);
    }

    *size = offset == 0 ? 4 : 2;
    *eof = offset == 4;
    return 0;
  }

  const std::string& path() const override { return path_; }
  mutable std::promise<void> entered;

 private:
  const std::string path_ = "image";
  std::shared_future<void> release_;
  mutable std::atomic<int> retries_{0};
};

void CopySparseFile(const std::string& directory) {
  std::promise<void> release;
  scoped_refptr<CopySource> source = new CopySource(release.get_future().share());
  auto entered = source->entered.get_future();
  int64_t reader_id = 0;
  assert(braft::file_service_add(source.get(), &reader_id) == 0);
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_max_byte_count_per_rpc", "4").empty());

  brpc::Server server;
  assert(server.AddService(braft::file_service(), brpc::SERVER_DOESNT_OWN_SERVICE) == 0);
  brpc::ServerOptions server_options;
  server_options.has_builtin_services = false;
  assert(server.Start("127.0.0.1:0", &server_options) == 0);

  braft::RemoteFileCopier copier;
  const std::string uri =
      std::string("remote://") + butil::endpoint2str(server.listen_address()).c_str() + "/" + std::to_string(reader_id);
  assert(copier.init("remote://bad", nullptr, nullptr) == -1);
  assert(copier.init(uri, nullptr, nullptr) == 0);

  const std::string want("a\0\0\0\0\0", 6);
  butil::IOBuf data;
  braft::CopyOptions options;
  options.retry_interval_ms = 1;
  options.max_retry = 1;
  assert(copier.copy_to_iobuf("retry", &data, &options) == 0 && data.to_string() == want);
  const auto output = directory + "/copy";
  assert(copier.copy_to_file("image", output, nullptr) == 0);
  std::ifstream copied(output, std::ios::binary);
  assert((std::string{std::istreambuf_iterator<char>(copied), {}} == want));

  auto session = copier.start_to_copy_to_iobuf("blocked", &data, nullptr);
  assert(session && entered.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
  session->cancel();
  session->join();
  session->cancel();
  assert(data.empty() && session->status().error_code() == ECANCELED);
  release.set_value();

  assert(braft::file_service_remove(reader_id) == 0);
  server.Stop(0);
  server.Join();
  assert(!GFLAGS_NAMESPACE::SetCommandLineOption("raft_max_byte_count_per_rpc", "131072").empty());
}
#endif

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
void DescribeEmptyRemoteSnapshot() {
  braft::LocalSnapshot remote;
  braft::Snapshot& snapshot = remote;
  std::vector<std::string> names{"old"};
  snapshot.list_files(&names);
  assert(names.empty() && snapshot.get_path().empty());

  braft::LocalFileMeta metadata;
  metadata.set_checksum("prior");
  assert(snapshot.get_file_meta("missing", &metadata) == -1 && metadata.checksum() == "prior");
  assert(snapshot.get_file_meta("missing", nullptr) == -1);
}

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
#ifdef QUORUMKIT_BRAFT_FILE_READER
  ReadSnapshotDirectory();
#endif
#ifdef QUORUMKIT_BRAFT_FILE_SERVICE
  PackSparseSegments();
  ServeRegisteredFile();
#endif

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

#if defined(QUORUMKIT_BRAFT_FILE_COPIER) && defined(QUORUMKIT_BRAFT_FILE_SERVICE)
  CopySparseFile(directory);
#endif
#ifdef QUORUMKIT_BRAFT_PROTOBUF_FILE
  RoundTripProtobufFile(directory);
#endif
#ifdef QUORUMKIT_BRAFT_SNAPSHOT_META_TABLE
  RoundTripSnapshotMetaTable(directory);
  DescribeEmptyRemoteSnapshot();
#endif

  assert(fs->delete_file(pattern, true) && !fs->path_exists(pattern));
}
