#include <fcntl.h>
#include <unistd.h>

#include <array>
#include <cassert>
#include <cerrno>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>

#include "quorumkit/abd/register.hpp"
#include "record_io.hpp"

namespace {
namespace abd = quorumkit::abd;
namespace fs = std::filesystem;

// Can a C++ process spend the same number as the Java writer? Take the
// same directory lock, reopen the last image and check both counters.
// This fixture tests clean handoffs. The Java store tests publication.
class Disk final : public abd::Store {
 public:
  std::optional<abd::Image> Load() override {
    std::ifstream file("image", std::ios::binary);
    file.exceptions(std::ios::badbit | std::ios::failbit);
    const std::string record(std::istreambuf_iterator<char>{file}, {});

    quorumkit::bytes::Reader in{record};
    const auto generation = in.Number();
    return abd::Image{generation, std::string(in.data)};
  }

  void Save(abd::Image image) override {
    assert(image.generation == Load()->generation + 1);
    quorumkit::bytes::Writer record;
    record.Long(image.generation);
    record.data.append(image.bytes);

    std::ofstream file("next", std::ios::binary);
    file.exceptions(std::ios::badbit | std::ios::failbit);
    file.write(record.data.data(), record.data.size());
    file.close();
    fs::rename("next", "image");
  }
};

void Exchange(size_t turn) {
  const std::array<std::string, 3> from_java{"", "星", std::string("\0\xff", 2)};
  const std::array<std::string, 3> from_cpp{std::string("\xff\0A", 3), "", "月"};
  Disk disk;
  auto peer = abd::Register::Reopen({"sign", 0, 1, 0, "Moon"}, disk);

  const auto read = peer.BeginRead();
  const auto& answer = std::get<abd::ReadResult>(read.completed.value());
  assert(answer.value == from_java.at(turn));
  assert(answer.tag.counter == 2 * turn + 1);
  assert(answer.request.sequence == 4 * turn + 2);

  const auto write = peer.BeginWrite(from_cpp.at(turn));
  const auto& receipt = std::get<abd::WriteReceipt>(write.completed.value());
  assert(receipt.tag.counter == 2 * turn + 2);
  assert(receipt.request.sequence == 4 * turn + 3);
}

}  // namespace

int main(int argc, char** argv) {
  assert(argc == 2);
  const int file = open("lock", O_RDWR);
  assert(file >= 0);
  struct flock lock{};
  lock.l_type = F_WRLCK;
  lock.l_whence = SEEK_SET;

  const int result = fcntl(file, F_SETLK, &lock);
  if (std::string_view(argv[1]) == "locked") {
    assert(result == -1 && (errno == EACCES || errno == EAGAIN));
  } else {
    assert(result == 0);
    Exchange(std::stoul(argv[1]));
  }
  assert(close(file) == 0);
}
