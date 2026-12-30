#include "../exchange.hpp"

#include <array>
#include <cassert>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>

#include "quorumkit/abd/register.hpp"

namespace {
namespace abd = quorumkit::abd;
namespace fs = std::filesystem;

std::string Read(const fs::path& path) {
  std::ifstream file(path, std::ios::binary);
  file.exceptions(std::ios::badbit | std::ios::failbit);
  return std::string(std::istreambuf_iterator<char>{file}, {});
}

void Write(const fs::path& path, const std::string& bytes) {
  std::ofstream file(path, std::ios::binary);
  file.exceptions(std::ios::badbit | std::ios::failbit);
  file.write(bytes.data(), bytes.size());
  file.close();
}

// Can a C++ process spend the same number as the Java writer? Take the
// same directory lock, reopen the last image and check both counters.
// This fixture tests clean handoffs. The Java store tests publication.
class Disk final : public abd::Store {
 public:
  explicit Disk(const fs::path& home = ".") : home_(home) {}

  std::optional<abd::Image> Load() override {
    const auto record = Read(home_ / "image");
    assert(record.size() > 8);

    // Java puts a big-endian generation before the register image.
    uint64_t generation = 0;
    for (size_t i = 0; i < 8; ++i) {
      generation = generation * 256 + static_cast<unsigned char>(record[i]);
    }

    return abd::Image{generation, record.substr(8)};
  }

  void Save(abd::Image image) override {
    assert(image.generation == Load()->generation + 1);

    std::string record;
    for (int shift = 56; shift >= 0; shift -= 8) {
      record.push_back(static_cast<char>(image.generation >> shift));
    }

    record.append(image.bytes);
    Write(home_ / "next", record);
    fs::rename(home_ / "next", home_ / "image");
  }

 private:
  const fs::path home_;
};

void Exchange(size_t turn) {
  const std::array<std::string, 3> from_java{"", "羽", std::string("\0\xff", 2)};
  const std::array<std::string, 3> from_cpp{std::string("\xff\0A", 3), "", "鵝"};
  Disk disk;
  auto peer = abd::Register::Reopen({"sign", 0, 1, 0, "Gale"}, disk);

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

// One process saves B's copy. A new process answers the next query from disk.
void Serve() {
  Disk first("first");
  auto a = abd::Register::Reopen({"doors", 0, 2, std::nullopt, "Gale"}, first);
  const auto step = a.Receive(1, Read("request"));
  assert(step.outgoing.size() == 1 && step.outgoing.front().to == 1);
  Write("response", step.outgoing.front().bytes);
}

// A and B both reserved one. B won the tie. A lost the reply to its first copy.
// Can the delayed reply complete the next write after a change of hosts?
void Writers() {
  Disk first("first");
  Disk second("second");
  auto a = abd::Register::Reopen({"doors", 0, 2, std::nullopt, "Gale"}, first);
  auto b = abd::Register::Reopen({"doors", 1, 2, std::nullopt, "Gale"}, second);
  assert((a.GetStatus().local == abd::Tag{1, 1}));
  assert((b.GetStatus().local == abd::Tag{1, 1}));

  const auto query = a.BeginWrite("鵝");
  const auto report = b.Receive(0, query.outgoing.at(0).bytes);
  const auto copy = a.Receive(1, report.outgoing.at(0).bytes);
  const auto stale = a.Receive(1, Read("late-ack"));
  assert(!stale.completed && stale.outgoing.empty());
  assert((a.GetStatus().pending == abd::Request{0, 2}));

  const auto ack = b.Receive(0, copy.outgoing.at(0).bytes);
  const auto done = a.Receive(1, ack.outgoing.at(0).bytes);
  const auto& receipt = std::get<abd::WriteReceipt>(done.completed.value());
  assert((receipt.tag == abd::Tag{2, 0}));
  assert((receipt.request == abd::Request{0, 2}));

  // Stop B after saving a new counter. Leave its copy for the next host.
  const auto ask = b.BeginWrite(std::string("\0\xff", 2));
  const auto answer = a.Receive(1, ask.outgoing.at(0).bytes);
  const auto pending = b.Receive(0, answer.outgoing.at(0).bytes);
  assert((b.GetStatus().pending == abd::Request{1, 2}));
  assert((b.GetStatus().local == abd::Tag{3, 1}));
  Write("late-copy", pending.outgoing.at(0).bytes);
}

}  // namespace

int main(int argc, char** argv) {
  assert(argc == 2);
  if (std::string_view(argv[1]) == "serve") {
    quorumkit::test::WithLock("first/lock", false, Serve);
    return 0;
  }

  if (std::string_view(argv[1]) == "writers") {
    quorumkit::test::WithLock("first/lock", false, [] { quorumkit::test::WithLock("second/lock", false, Writers); });
    return 0;
  }

  quorumkit::test::TakeTurn("lock", argv[1], Exchange);
}
