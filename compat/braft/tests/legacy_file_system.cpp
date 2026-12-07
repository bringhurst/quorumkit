#include <braft/file_system_adaptor.h>

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string>
#include <string_view>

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

  assert(fs->delete_file(pattern, true) && !fs->path_exists(pattern));
}
