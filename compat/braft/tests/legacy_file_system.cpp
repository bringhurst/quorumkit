#include <braft/file_system_adaptor.h>

#include <cassert>
#include <cstdlib>
#include <filesystem>
#include <memory>
#include <string_view>

int main() {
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
