// The archive saved part zero and lost the reply. Can the worker
// identify the existing part without overwriting another job?
#include <unistd.h>

#include <algorithm>
#include <cassert>
#include <cstdlib>
#include <map>
#include <tuple>

#include "destination_contract.hpp"

namespace quorumkit::backup {
namespace {

using test::Refuses;
using test::Wait;
namespace fs = std::filesystem;

// The in-memory provider has independent object names and can lose a
// reply on either side of creation. It makes no durability claim.
class Memory : public Destination {
 public:
  enum class Fault { kNone, kBefore, kAfter, kShort };
  Fault fault = Fault::kNone;
  using Name = std::tuple<std::string, std::string, std::optional<uint32_t>>;
  std::map<Name, std::string> objects;

  Creation Create(const Key& key, uint64_t size, const SourceRead& read, Deadline deadline) override {
    deadline.Check();
    const Name name{key.instance, key.job, key.part};
    if (objects.contains(name)) return Creation::kExists;
    if (fault == Fault::kBefore) return Creation::kUnknown;

    std::string buffer(size, '\0');
    if (size) read(0, buffer);
    deadline.Check();
    if (!objects.try_emplace(name, std::move(buffer)).second) return Creation::kExists;
    return fault == Fault::kAfter ? Creation::kUnknown : Creation::kCreated;
  }

  void Open(const Key& key, uint64_t size, const Sink& write, Deadline deadline) override {
    deadline.Check();
    const auto found = objects.find({key.instance, key.job, key.part});
    if (found == objects.end()) throw std::system_error(std::make_error_code(std::errc::no_such_file_or_directory));
    if (found->second.size() != size) throw std::runtime_error("length");
    if (size) write(std::span(found->second).first(fault == Fault::kShort ? size - 1 : size));
  }
};

void LostReplies() {
  Memory destination;
  test::Contract(destination, "fees");
  const Key key{"fees", "lost", 0};
  destination.fault = Memory::Fault::kBefore;
  Refuses<std::system_error>([&] { StoreExact(destination, key, "7", Wait()); });
  const auto count = destination.objects.size();
  destination.fault = Memory::Fault::kAfter;
  StoreExact(destination, key, "7", Wait());
  assert(destination.objects.size() == count + 1);
  destination.fault = Memory::Fault::kShort;
  Refuses<std::runtime_error>([&] { StoreExact(destination, key, "7", Wait()); });
}

void OnDisk() {
  auto pattern = (fs::temp_directory_path() / "quorumkit-objects.XXXXXX").string();
  assert(mkdtemp(pattern.data()));
  const fs::path root(pattern);
  auto destination = Directory(root);
  const Key key{"fees", "partial", 0};
  Refuses<std::length_error>(
      [&] { (void)destination->Create(key, UINT64_MAX, [](auto, auto) { assert(false); }, Wait()); });
  assert(fs::is_empty(root));

  // Interrupt the source after the first private write. A new owner
  // must still see a missing key and be able to finish the same part.
  Refuses<std::runtime_error>([&] {
    (void)destination->Create(
        key, 65537,
        [](uint64_t offset, std::span<char> out) {
          if (offset != 0) throw std::runtime_error("Source unavailable");
          std::ranges::fill(out, '7');
        },
        Wait());
  });
  assert(!fs::exists(root / "v1/fees/partial/parts/0"));
  StoreExact(*destination, key, std::string(65537, '7'), Wait());
  test::Contract(*destination, "fees");
  destination.reset();

  auto reopened = Directory(root);
  StoreExact(*reopened, {"fees", "first", {}}, "manifest", Wait());
  Refuses<std::invalid_argument>([&] { StoreExact(*reopened, {"fees", "../other", 1}, "file", Wait()); });
  Refuses<std::invalid_argument>([&] { StoreExact(*reopened, {"Fees", "first", 1}, "file", Wait()); });
  const auto parts = root / "v1/fees/first/parts";
  fs::create_symlink(parts / "0", parts / "2");
  Refuses<std::runtime_error>([&] { StoreExact(*reopened, {"fees", "first", 2}, "7", Wait()); });
  fs::create_directory_symlink(root / "v1/fees/first", root / "v1/fees/alias");
  Refuses<std::system_error>([&] { StoreExact(*reopened, {"fees", "alias", 1}, "file", Wait()); });
  for (const auto& file : fs::recursive_directory_iterator(root)) {
    assert(!file.path().filename().string().starts_with(".part-"));
  }
  reopened.reset();
  fs::remove_all(root);
}

}  // namespace
}  // namespace quorumkit::backup

int main() {
  quorumkit::backup::LostReplies();
  quorumkit::backup::OnDisk();
}
